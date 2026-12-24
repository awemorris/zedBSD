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
 *
 * A graph's text is a line for its entry, then each block's line (its kind or
 * first offset, its edges and dominator) and a line for each of its nodes.
 * The values are numbered v0 on in the order of the blocks and their nodes,
 * whatever their ids, so that the text does not move when the making of a
 * graph changes its ids; a node with no value has no number.  A node that
 * may leave the compiled code is followed by its state.  A phi or an int32
 * constant that a specialized graph holds unboxed says as what.
 */

#include "vm/jit/ir.h"
#include "vm/bytecode.h"

#include <errno.h>
#include <stdlib.h>

/* The registers of one word of a set. */
#define DUMP_BITS	32U

static int dump_flow_block(const struct vm_jit_flow *flow, uint32_t index, struct wb_buffer *out);
static int dump_set(const struct vm_jit_flow *flow, const uint32_t *set, struct wb_buffer *out);
static void dump_number(const struct vm_jit_ir *graph, uint32_t *values);
static int dump_block(const struct vm_jit_ir *graph, uint32_t id, const uint32_t *values, struct wb_buffer *out);
static int dump_edges(const struct vm_jit_ir *graph, uint32_t id, struct wb_buffer *out);
static int dump_node(const struct vm_jit_ir *graph, uint32_t node, const uint32_t *values, struct wb_buffer *out);
static const char *dump_name(const struct vm_jit_ir_node *node);
static const char *dump_kind(const struct vm_jit_ir_node *node);
static int dump_attributes(const struct vm_jit_ir_node *node, struct wb_buffer *out);
static int dump_arguments(const struct vm_jit_ir *graph, const struct vm_jit_ir_node *node, const uint32_t *values, struct wb_buffer *out);
static int dump_state(const struct vm_jit_ir *graph, uint32_t state, const uint32_t *values, struct wb_buffer *out);
static int dump_value(const struct vm_jit_ir *graph, uint32_t value, const uint32_t *values, struct wb_buffer *out);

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

/*
 * Writes a graph as text.  Returns 0, ENOMEM, or the error of a buffer that
 * could not grow.
 */
int
vm_jit_ir_dump(
	const struct vm_jit_ir *graph,
	struct wb_buffer *out)
{
	uint32_t *values;
	const char *kind;
	uint32_t id;
	size_t count;
	int error;

	/* The values' numbers, one place a node. */
	count = graph->node_count;
	if (count == 0)
		count = 1;
	values = malloc(count * sizeof(*values));
	if (values == NULL)
		return ENOMEM;
	dump_number(graph, values);

	/* The entry, then each block in the order of the ids. */
	kind = "loop";
	if (graph->entry_kind == VM_JIT_IR_ENTRY_CALL)
		kind = "call";
	error = wb_buffer_printf(out, "ir entry=%u %s blocks=%u\n", graph->entry_pc, kind, graph->block_count);
	for (id = 0; error == 0 && id < graph->block_count; id++)
		error = dump_block(graph, id, values, out);
	free(values);
	if (error != 0)
		return error;

	/* Succeeded: the graph is written. */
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

/* Numbers the values in the order of the blocks and of each block's nodes; NONE for a node without. */
static void
dump_number(
	const struct vm_jit_ir *graph,
	uint32_t *values)
{
	uint32_t id;
	uint32_t node;
	uint32_t number;
	uint32_t steps;

	/* Nothing has a number yet. */
	for (node = 0; node < graph->node_count; node++)
		values[node] = VM_JIT_IR_NONE;

	/* Block after block; a wrong list (a cycle, an id out of the table) ends at the graph's size. */
	number = 0;
	for (id = 0; id < graph->block_count; id++) {
		steps = 0;
		for (node = graph->blocks[id].first;
		     node < graph->node_count && steps < graph->node_count;
		     node = graph->nodes[node].next) {
			steps++;
			if (graph->nodes[node].repr == VM_JIT_REPR_NONE)
				continue;
			values[node] = number;
			number++;
		}
	}
}

/* Writes one block's line and its nodes. */
static int
dump_block(
	const struct vm_jit_ir *graph,
	uint32_t id,
	const uint32_t *values,
	struct wb_buffer *out)
{
	const struct vm_jit_ir_block *block;
	uint32_t node;
	uint32_t steps;
	int error;

	/* What kind of block it is, or where its instructions start. */
	block = &graph->blocks[id];
	error = wb_buffer_printf(out, "b%u", id);
	if (error == 0) {
		if (block->kind == VM_JIT_IR_BLOCK_ENTRY)
			error = wb_buffer_append_string(out, " entry");
		else if (block->kind == VM_JIT_IR_BLOCK_EDGE)
			error = wb_buffer_append_string(out, " edge");
		else
			error = wb_buffer_printf(out, " pc=%u", block->pc);
	}

	/* Its edges and dominator, then its nodes; a wrong list ends at the graph's size. */
	if (error == 0)
		error = dump_edges(graph, id, out);
	steps = 0;
	for (node = block->first;
	     error == 0 && node < graph->node_count && steps < graph->node_count;
	     node = graph->nodes[node].next) {
		steps++;
		error = dump_node(graph, node, values, out);
	}
	if (error != 0)
		return error;

	/* Succeeded: the block is written. */
	return 0;
}

/* Writes the rest of a block's line: a loop's mark, the edges in, the dominator and the edges out. */
static int
dump_edges(
	const struct vm_jit_ir *graph,
	uint32_t id,
	struct wb_buffer *out)
{
	const struct vm_jit_ir_block *block;
	uint32_t edge;
	int error;

	block = &graph->blocks[id];
	error = 0;
	if ((block->flags & VM_JIT_IR_BLOCK_LOOP) != 0U)
		error = wb_buffer_append_string(out, " loop");

	/* The entry's block has no edge in and no dominator. */
	if (error == 0 && id != 0) {
		error = wb_buffer_append_string(out, " <-");
		for (edge = 0; error == 0 && edge < block->pred_count; edge++)
			error = wb_buffer_printf(out, " b%u", graph->preds[block->preds + edge]);
		if (error == 0 && block->idom == VM_JIT_IR_NONE)
			error = wb_buffer_append_string(out, " idom=?");
		else if (error == 0)
			error = wb_buffer_printf(out, " idom=b%u", block->idom);
	}

	/* The edges out. */
	if (error == 0)
		error = wb_buffer_append_string(out, " ->");
	for (edge = 0; error == 0 && edge < block->succ_count; edge++)
		error = wb_buffer_printf(out, " b%u", block->succ[edge]);
	if (error == 0)
		error = wb_buffer_append_string(out, "\n");
	if (error != 0)
		return error;

	/* Succeeded: the line is written. */
	return 0;
}

/* Writes one node's line. */
static int
dump_node(
	const struct vm_jit_ir *graph,
	uint32_t node,
	const uint32_t *values,
	struct wb_buffer *out)
{
	const struct vm_jit_ir_node *made;
	const char *name;
	int error;

	/* Its number, when it has a value. */
	made = &graph->nodes[node];
	error = wb_buffer_append_string(out, "  ");
	if (error == 0 && values[node] != VM_JIT_IR_NONE)
		error = wb_buffer_printf(out, "v%u = ", values[node]);

	/* Its name, what comes with it and its instruction's offset. */
	name = dump_name(made);
	if (error == 0)
		error = wb_buffer_append_string(out, name);
	if (error == 0)
		error = dump_attributes(made, out);

	/* Its arguments and its state. */
	if (error == 0)
		error = dump_arguments(graph, made, values, out);
	if (error == 0 && made->state != VM_JIT_IR_NONE)
		error = dump_state(graph, made->state, values, out);
	if (error == 0)
		error = wb_buffer_append_string(out, "\n");
	if (error != 0)
		return error;

	/* Succeeded: the node is written. */
	return 0;
}

/* Gives a node's name: the instruction's for the nodes of instructions, the operation's for the others. */
static const char *
dump_name(
	const struct vm_jit_ir_node *node)
{
	if (node->op >= VM_JIT_IR_GENERIC && node->op < VM_JIT_IR_EXITS && node->op != VM_JIT_IR_JUMP &&
	    node->opcode < VM_OPCODE_COUNT)
		return vm_opcodes[node->opcode].name;

	/* A node that is no instruction, or names none. */
	return vm_jit_ir_op_name(node->op);
}

/*
 * Gives the word for how a phi or a constant is held, or NULL for one held
 * boxed and for every other node, whose name says it.
 */
static const char *
dump_kind(
	const struct vm_jit_ir_node *node)
{
	if (node->op != VM_JIT_IR_PHI && node->op != VM_JIT_IR_INT)
		return NULL;

	/* The kinds there are. */
	switch (node->repr) {
	case VM_JIT_REPR_INT32:
		return "int32";
	case VM_JIT_REPR_DOUBLE:
		return "double";
	case VM_JIT_REPR_BOOL:
		return "bool";
	default:
		break;
	}

	/* Boxed: nothing to say. */
	return NULL;
}

/* Writes a node's register, immediate, constant or kind of result, and its instruction's offset. */
static int
dump_attributes(
	const struct vm_jit_ir_node *node,
	struct wb_buffer *out)
{
	const char *kind;
	int error;

	error = 0;
	switch (node->op) {
	case VM_JIT_IR_ENTRY:
	case VM_JIT_IR_PHI:
		error = wb_buffer_printf(out, " r%u", node->aux);
		break;
	case VM_JIT_IR_INT:
		error = wb_buffer_printf(out, " %d", (int)node->aux);
		break;
	case VM_JIT_IR_POOL:
		error = wb_buffer_printf(out, " c%u", node->aux);
		break;
	case VM_JIT_IR_PROJ:
		if (node->aux == 1U)
			error = wb_buffer_append_string(out, " 1");
		else if (node->aux == 0U)
			error = wb_buffer_append_string(out, " next");
		else
			error = wb_buffer_append_string(out, " ?");
		break;
	default:
		break;
	}

	/* How it is held, when not boxed. */
	kind = dump_kind(node);
	if (error == 0 && kind != NULL)
		error = wb_buffer_printf(out, " %s", kind);

	/* Its instruction's offset. */
	if (error == 0 && node->pc != VM_JIT_IR_NONE)
		error = wb_buffer_printf(out, " @%u", node->pc);
	if (error != 0)
		return error;

	/* Succeeded: they are written. */
	return 0;
}

/* Writes a node's arguments as (v1, v2); a loop's next value has the loop's node alone, which has no number. */
static int
dump_arguments(
	const struct vm_jit_ir *graph,
	const struct vm_jit_ir_node *node,
	const uint32_t *values,
	struct wb_buffer *out)
{
	uint32_t index;
	uint32_t argument;
	int error;

	/* Nothing to show. */
	if (node->arg_count == 0U)
		return 0;
	if (node->op == VM_JIT_IR_PROJ && node->aux == 0U)
		return 0;

	/* The values, a comma between two. */
	error = wb_buffer_append_string(out, " (");
	for (index = 0; error == 0 && index < node->arg_count; index++) {
		argument = graph->args[node->args + index];
		if (index > 0U)
			error = wb_buffer_append_string(out, ", ");
		if (error == 0)
			error = dump_value(graph, argument, values, out);
	}

	/* The list is closed. */
	if (error == 0)
		error = wb_buffer_append_string(out, ")");
	if (error != 0)
		return error;

	/* Succeeded: the arguments are written. */
	return 0;
}

/* Writes a state as {r0=v0 r1=v3}. */
static int
dump_state(
	const struct vm_jit_ir *graph,
	uint32_t state,
	const uint32_t *values,
	struct wb_buffer *out)
{
	const struct vm_jit_ir_entry *entry;
	uint32_t index;
	int error;

	/* The registers in their order. */
	error = wb_buffer_append_string(out, " {");
	for (index = 0; error == 0 && index < graph->states[state].count; index++) {
		entry = &graph->entries[graph->states[state].first + index];
		if (index > 0U)
			error = wb_buffer_append_string(out, " ");
		if (error == 0)
			error = wb_buffer_printf(out, "r%u=", entry->reg);
		if (error == 0)
			error = dump_value(graph, entry->value, values, out);
	}

	/* The state is closed. */
	if (error == 0)
		error = wb_buffer_append_string(out, "}");
	if (error != 0)
		return error;

	/* Succeeded: the state is written. */
	return 0;
}

/* Writes a value's number; v? for one that has none, which only a broken graph refers to. */
static int
dump_value(
	const struct vm_jit_ir *graph,
	uint32_t value,
	const uint32_t *values,
	struct wb_buffer *out)
{
	int error;

	if (value >= graph->node_count || values[value] == VM_JIT_IR_NONE)
		error = wb_buffer_append_string(out, "v?");
	else
		error = wb_buffer_printf(out, "v%u", values[value]);
	if (error != 0)
		return error;

	/* Succeeded: the value is written. */
	return 0;
}
