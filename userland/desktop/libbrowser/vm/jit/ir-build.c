/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The graph of one entry of a unit (ir.h), made from its flow in static
 * single assignment form.
 *
 * Block 0 is made up to hold the entry's values alone; then come the blocks
 * the entry reaches, in reverse postorder, not following the edges to
 * handlers, with a block of its own on the edge on which a for-in or for-of
 * loop goes on (where the loop's next value is written).  So a block comes
 * after all its predecessors but those of a loop's edge.
 *
 * The blocks are filled in the order of their ids.  A block's registers come
 * from its predecessors' ends (the list each block keeps of the registers
 * alive there), a phi standing where they differ and wherever a loop's edge
 * comes in; then its instructions turn into nodes, with a state before each
 * that may leave.  The loops' phis get their arguments at the end, and the
 * phis that stand for one value alone are taken out again.
 *
 * With the types of the unit's numbers, the instructions on numbers turn into
 * typed operations instead (ir-type.c), every instruction that writes a value
 * gets a state, and the phis are typed once they all are there.
 */

#include "vm/jit/ir.h"
#include "vm/bytecode.h"

#include <errno.h>
#include <string.h>

/* The marks of an instruction that may leave the compiled code and so needs a state. */
#define IR_LEAVES	(VM_JIT_IR_THROW | VM_JIT_IR_STOP | VM_JIT_IR_COLLECT | VM_JIT_IR_SCRIPT | VM_JIT_IR_FRAME | \
			 VM_JIT_IR_EXIT)

/* What the making of a graph works with; its tables are in the arena. */
struct ir_build {
	struct vm_jit_ir *graph;
	struct vm_jit_flow *flow;
	struct wb_arena arena;
	uint32_t *order;		/* the flow's blocks the entry reaches */
	uint32_t order_count;
	uint32_t *graph_block;		/* by flow block: its block of the graph, NONE for those not reached */
	uint32_t *current;		/* by register: its value now, NONE without */
	uint32_t *rows;			/* the sets before each instruction of a block */
	struct vm_jit_ir_typing typing;	/* the specialization's; its types are NULL for a graph without */
};

static int ir_build_graph(struct ir_build *build, uint32_t root);
static int ir_build_tables(struct ir_build *build);
static int ir_build_blocks(struct ir_build *build, uint32_t root);
static int ir_build_edges(struct ir_build *build);
static int ir_build_entry(struct ir_build *build, uint32_t root);
static int ir_build_head(struct ir_build *build, uint32_t id);
static int ir_build_head_value(struct ir_build *build, uint32_t id, uint32_t reg);
static int ir_build_body(struct ir_build *build, uint32_t id);
static int ir_build_instruction(struct ir_build *build, uint32_t id, uint32_t pc, const uint32_t *before);
static int ir_build_plain(struct ir_build *build, uint32_t id, uint32_t pc);
static int ir_build_general(struct ir_build *build, uint32_t id, uint32_t pc, const uint32_t *before);
static int ir_build_typed(struct ir_build *build, uint32_t id, uint32_t pc, const uint32_t *before, int *done);
static int ir_build_arguments(struct ir_build *build, uint32_t node, uint32_t pc);
static int ir_build_state(struct ir_build *build, uint32_t pc, const uint32_t *before, uint32_t *state);
static int ir_build_edge(struct ir_build *build, uint32_t id);
static int ir_build_outs(struct ir_build *build, uint32_t id, const uint32_t *set);
static int ir_build_node(struct ir_build *build, uint32_t id, uint32_t op, uint32_t arg_count, uint32_t pc, uint32_t opcode, uint32_t *node);
static int ir_build_loop_phis(struct ir_build *build);
static int ir_build_trivial_phis(struct ir_build *build);
static int ir_build_phi_value(const struct vm_jit_ir *graph, uint32_t *forward, uint32_t phi, uint32_t *value);
static uint32_t ir_resolve(uint32_t *forward, uint32_t value);
static uint32_t ir_out_value(const struct vm_jit_ir *graph, uint32_t block, uint32_t reg);
static uint32_t ir_set_count(const uint32_t *set, uint32_t words);

/*
 * Makes the graph of the entry at pc, the head of a block the unit's first
 * instruction reaches; kind is VM_JIT_IR_ENTRY_CALL or _LOOP.  graph is
 * empty or not yet initialized.  With types, the instructions are specialized
 * by them and the graph is not the builder's plain one (fresh is 0).  Returns
 * 0, ENOMEM, E2BIG when a table would pass its limit, or EINVAL for a pc that
 * is no such head or when the liveness or the opcodes' table does not fit the
 * unit.  On a failure the graph is left empty.  The unit must be one
 * vm_jit_ir_refusal takes, but for its handlers, which are not followed.
 */
int
vm_jit_ir_build(
	struct vm_jit_ir *graph,
	struct vm_jit_flow *flow,
	uint32_t pc,
	uint32_t kind,
	const struct vm_jit_ir_types *types)
{
	struct ir_build build;
	uint32_t root;
	int error;

	/* An empty graph. */
	vm_jit_ir_init(graph);

	/* A call enters at the first instruction and a loop at its head: nothing else is an entry. */
	if (kind != VM_JIT_IR_ENTRY_CALL && kind != VM_JIT_IR_ENTRY_LOOP)
		return EINVAL;
	if (kind == VM_JIT_IR_ENTRY_CALL && pc != 0U)
		return EINVAL;

	/* The entry is the head of a block that the unit's start reaches. */
	if (pc >= flow->code->word_count)
		return EINVAL;
	root = flow->block_of[pc];
	if (root == VM_JIT_IR_NONE || flow->blocks[root].number == VM_JIT_IR_NONE)
		return EINVAL;

	/* Made with tables of its own, which go when it is made. */
	memset(&build, 0, sizeof(build));
	build.graph = graph;
	build.flow = flow;
	build.typing.graph = graph;
	build.typing.types = types;
	wb_arena_init(&build.arena, 0);
	graph->flow = flow;
	graph->entry_pc = pc;
	graph->entry_kind = kind;
	error = ir_build_graph(&build, root);
	wb_arena_release(&build.arena);
	if (error != 0) {
		vm_jit_ir_release(graph);
		return error;
	}

	/* Succeeded: the graph is as the builder made it, or specialized. */
	if (types == NULL)
		graph->fresh = 1;
	else
		graph->specialized = 1;
	return 0;
}

/* Makes the whole graph from its root block of the flow. */
static int
ir_build_graph(
	struct ir_build *build,
	uint32_t root)
{
	uint32_t id;
	int error;

	/* The work tables, the blocks and the edges. */
	error = ir_build_tables(build);
	if (error != 0)
		return error;
	error = ir_build_blocks(build, root);
	if (error != 0)
		return error;
	error = ir_build_edges(build);
	if (error != 0)
		return error;

	/* Block 0, then every other block in the order of the ids. */
	error = ir_build_entry(build, root);
	if (error != 0)
		return error;
	for (id = 1; id < build->graph->block_count; id++) {
		error = ir_build_head(build, id);
		if (error != 0)
			return error;
		if (build->graph->blocks[id].kind == VM_JIT_IR_BLOCK_EDGE)
			error = ir_build_edge(build, id);
		else
			error = ir_build_body(build, id);
		if (error != 0)
			return error;
	}

	/* The phis of the loops, the needless ones out, and the dominators. */
	error = ir_build_loop_phis(build);
	if (error != 0)
		return error;
	error = ir_build_trivial_phis(build);
	if (error != 0)
		return error;

	/* A specialized graph's phis are typed, and what that makes needless goes. */
	if (build->typing.types != NULL) {
		error = vm_jit_ir_type_finish(build->graph, &build->arena);
		if (error != 0)
			return error;
	}
	vm_jit_ir_dominators(build->graph);

	/* Succeeded: the graph is made. */
	return 0;
}

/* Takes the room for the tables the making works with. */
static int
ir_build_tables(
	struct ir_build *build)
{
	const struct vm_jit_flow *flow;
	size_t registers;
	size_t rows;

	/* At least one item each, so that no table is empty. */
	flow = build->flow;
	registers = flow->code->register_count;
	if (registers == 0)
		registers = 1;
	rows = (size_t)flow->insns_most * flow->words;
	if (rows == 0)
		rows = 1;

	/* The order, the blocks' table, the registers' values and the sets before the instructions. */
	build->order = wb_arena_alloc(&build->arena, (size_t)flow->block_count * sizeof(*build->order));
	if (build->order == NULL)
		return ENOMEM;
	build->graph_block = wb_arena_alloc(&build->arena, (size_t)flow->block_count * sizeof(*build->graph_block));
	if (build->graph_block == NULL)
		return ENOMEM;
	build->current = wb_arena_alloc(&build->arena, registers * sizeof(*build->current));
	if (build->current == NULL)
		return ENOMEM;
	build->rows = wb_arena_alloc(&build->arena, rows * sizeof(*build->rows));
	if (build->rows == NULL)
		return ENOMEM;

	/* A block's instructions check at most two values each. */
	if (build->typing.types != NULL) {
		build->typing.checked_room = 2U * flow->insns_most + 2U;
		build->typing.checked = wb_arena_alloc(&build->arena,
						       (size_t)build->typing.checked_room * sizeof(*build->typing.checked));
		if (build->typing.checked == NULL)
			return ENOMEM;
	}

	/* Succeeded: the tables have room. */
	return 0;
}

/* Makes the graph's blocks: the entry's, then each reached block of the flow in order, with its edge block. */
static int
ir_build_blocks(
	struct ir_build *build,
	uint32_t root)
{
	struct vm_jit_flow *flow;
	const struct vm_jit_flow_block *block;
	uint32_t index;
	uint32_t id;
	uint32_t found;
	uint32_t opcode;
	int error;

	/* The reached blocks, not following the edges to handlers. */
	flow = build->flow;
	build->order_count = vm_jit_flow_order(flow, root, 0, build->order);
	for (index = 0; index < flow->block_count; index++)
		build->graph_block[index] = VM_JIT_IR_NONE;

	/* The entry's block. */
	error = vm_jit_ir_add_block(build->graph, VM_JIT_IR_BLOCK_ENTRY, &id);
	if (error != 0)
		return error;
	build->graph->blocks[id].pc = build->graph->entry_pc;

	/* The others, a next loop's edge block right after the loop's block. */
	for (index = 0; index < build->order_count; index++) {
		found = build->order[index];
		block = &flow->blocks[found];
		error = vm_jit_ir_add_block(build->graph, VM_JIT_IR_BLOCK_BODY, &id);
		if (error != 0)
			return error;
		build->graph->blocks[id].flow = found;
		build->graph->blocks[id].pc = block->start;
		build->graph_block[found] = id;
		opcode = flow->code->words[block->last];
		if (vm_jit_ir_opcodes[opcode].flow != VM_JIT_FLOW_NEXT)
			continue;
		error = vm_jit_ir_add_block(build->graph, VM_JIT_IR_BLOCK_EDGE, &id);
		if (error != 0)
			return error;
		build->graph->blocks[id].flow = found;
		build->graph->blocks[id].pc = block->last;
	}

	/* Succeeded: the blocks are made. */
	return 0;
}

/* Gives every block its successors and links the predecessors. */
static int
ir_build_edges(
	struct ir_build *build)
{
	struct vm_jit_ir *graph;
	const struct vm_jit_flow_block *block;
	struct vm_jit_ir_block *made;
	uint32_t id;
	uint32_t edge;
	uint32_t found;
	uint32_t opcode;
	int error;

	/* The entry goes to the block of its pc. */
	graph = build->graph;
	found = build->flow->block_of[graph->entry_pc];
	graph->blocks[0].succ_count = 1;
	graph->blocks[0].succ[0] = build->graph_block[found];

	/* A loop's next block goes to its edge block and to the end; the edge block on. */
	for (id = 1; id < graph->block_count; id++) {
		made = &graph->blocks[id];
		if (made->kind != VM_JIT_IR_BLOCK_BODY)
			continue;
		block = &build->flow->blocks[made->flow];
		made->succ_count = block->succ_count;
		for (edge = 0; edge < block->succ_count; edge++) {
			found = block->succ[edge];
			made->succ[edge] = build->graph_block[found];
		}
		opcode = build->flow->code->words[block->last];
		if (vm_jit_ir_opcodes[opcode].flow != VM_JIT_FLOW_NEXT)
			continue;
		graph->blocks[id + 1U].succ_count = 1;
		graph->blocks[id + 1U].succ[0] = made->succ[0];
		made->succ[0] = id + 1U;
	}

	/* The edges in. */
	error = vm_jit_ir_link_preds(graph);
	if (error != 0)
		return error;

	/* Succeeded: the edges are made. */
	return 0;
}

/*
 * Makes the values of the entry in block 0.  A register alive at the root is
 * what the frame holds; but at a call whose first instruction no loop comes
 * back to, a register that is no parameter holds undefined.
 */
static int
ir_build_entry(
	struct ir_build *build,
	uint32_t root)
{
	const struct vm_code *code;
	const uint32_t *live;
	uint32_t undefined;
	uint32_t node;
	uint32_t reg;
	int alive;
	int parameter;
	int single;
	int error;

	/* What is alive at the root, and whether only the entry comes to it. */
	code = build->flow->code;
	live = &build->flow->live_in[(size_t)root * build->flow->words];
	single = 0;
	if (build->graph->entry_kind == VM_JIT_IR_ENTRY_CALL && build->graph->blocks[1].pred_count == 1U)
		single = 1;
	undefined = VM_JIT_IR_NONE;
	memset(build->current, 0xff, (size_t)code->register_count * sizeof(*build->current));

	/* Register after register, the undefined values sharing one node. */
	for (reg = 0; reg < code->register_count; reg++) {
		alive = vm_jit_ir_set_has(live, reg);
		if (!alive)
			continue;

		/* A parameter, or the arguments object's register, is given by the call. */
		parameter = 0;
		if (reg < code->parameter_count)
			parameter = 1;
		if ((code->flags & VM_CODE_ARGUMENTS) != 0U && reg == code->arguments_register)
			parameter = 1;
		if (!single || parameter) {
			error = ir_build_node(build, 0, VM_JIT_IR_ENTRY, 0, VM_JIT_IR_NONE, VM_OP_NOP, &node);
			if (error != 0)
				return error;
			build->graph->nodes[node].repr = VM_JIT_REPR_BOXED;
			build->graph->nodes[node].aux = reg;
			build->current[reg] = node;
			continue;
		}

		/* The first register that holds undefined makes the node they share. */
		if (undefined == VM_JIT_IR_NONE) {
			error = ir_build_node(build, 0, VM_JIT_IR_UNDEFINED, 0, VM_JIT_IR_NONE, VM_OP_NOP, &undefined);
			if (error != 0)
				return error;
			build->graph->nodes[undefined].repr = VM_JIT_REPR_BOXED;
		}

		build->current[reg] = undefined;
	}

	/* It goes on to the root; its end holds the root's registers. */
	error = ir_build_node(build, 0, VM_JIT_IR_JUMP, 0, VM_JIT_IR_NONE, VM_OP_NOP, &node);
	if (error != 0)
		return error;
	error = ir_build_outs(build, 0, live);
	if (error != 0)
		return error;

	/* Succeeded: the entry is made. */
	return 0;
}

/* Gives a block's registers their values at its start, from its predecessors' ends and phis. */
static int
ir_build_head(
	struct ir_build *build,
	uint32_t id)
{
	const struct vm_jit_ir_block *made;
	const uint32_t *live;
	uint32_t found;
	uint32_t next;
	uint32_t reg;
	uint32_t registers;
	int alive;
	int error;

	/* The registers alive at its start: for an edge block, those of the block it goes on to. */
	made = &build->graph->blocks[id];
	found = made->flow;
	if (made->kind == VM_JIT_IR_BLOCK_EDGE) {
		next = made->succ[0];
		found = build->graph->blocks[next].flow;
	}

	/* Those registers. */
	live = &build->flow->live_in[(size_t)found * build->flow->words];

	/* Nothing is known before; each live register gets a value. */
	registers = build->flow->code->register_count;
	memset(build->current, 0xff, (size_t)registers * sizeof(*build->current));
	for (reg = 0; reg < registers; reg++) {
		alive = vm_jit_ir_set_has(live, reg);
		if (!alive)
			continue;
		error = ir_build_head_value(build, id, reg);
		if (error != 0)
			return error;
	}

	/* Succeeded: the block's registers have their values. */
	return 0;
}

/*
 * The value of one register at a block's start: a phi when a loop's edge
 * comes in or the predecessors differ, else the one value they give.  The
 * loop's next value is not at the end of a for-in or for-of block, and is
 * put in by the edge block itself.
 */
static int
ir_build_head_value(
	struct ir_build *build,
	uint32_t id,
	uint32_t reg)
{
	struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *made;
	uint32_t pred;
	uint32_t edge;
	uint32_t count;
	uint32_t node;
	uint32_t value;
	uint32_t first;
	int back;
	int differs;
	int error;

	/* Whether a loop's edge comes in. */
	graph = build->graph;
	made = &graph->blocks[id];
	count = made->pred_count;
	back = 0;
	if ((made->flags & VM_JIT_IR_BLOCK_LOOP) != 0U)
		back = 1;

	/* One block before it: what that one ends with. */
	if (count == 1U && !back) {
		pred = graph->preds[made->preds];
		build->current[reg] = ir_out_value(graph, pred, reg);
		if (build->current[reg] == VM_JIT_IR_NONE && made->kind != VM_JIT_IR_BLOCK_EDGE)
			return EINVAL;
		return 0;
	}

	/* The predecessors that are done: do they give one value? */
	first = VM_JIT_IR_NONE;
	differs = back;
	for (edge = 0; edge < count && !back; edge++) {
		pred = graph->preds[made->preds + edge];
		value = ir_out_value(graph, pred, reg);
		if (value == VM_JIT_IR_NONE)
			return EINVAL;
		if (edge == 0)
			first = value;
		else if (value != first)
			differs = 1;
	}

	/* One value needs no phi. */
	if (!differs) {
		build->current[reg] = first;
		return 0;
	}

	/* A phi; a loop's gets its arguments when every block is done. */
	error = ir_build_node(build, id, VM_JIT_IR_PHI, count, VM_JIT_IR_NONE, VM_OP_NOP, &node);
	if (error != 0)
		return error;
	graph->nodes[node].repr = VM_JIT_REPR_BOXED;
	graph->nodes[node].aux = reg;
	build->current[reg] = node;

	/* Its arguments, when every block before it is done. */
	for (edge = 0; edge < count && !back; edge++) {
		pred = graph->preds[graph->blocks[id].preds + edge];
		graph->args[graph->nodes[node].args + edge] = ir_out_value(graph, pred, reg);
	}

	/* Succeeded: the register has its phi. */
	return 0;
}

/* Turns a block's instructions into nodes and ends it, keeping the registers alive at its end. */
static int
ir_build_body(
	struct ir_build *build,
	uint32_t id)
{
	const struct vm_jit_flow_block *block;
	const struct vm_code *code;
	uint32_t found;
	uint32_t index;
	uint32_t pc;
	uint32_t node;
	int error;

	/* The sets before its instructions. */
	found = build->graph->blocks[id].flow;
	block = &build->flow->blocks[found];
	code = build->flow->code;
	vm_jit_flow_before(build->flow, found, build->rows);

	/* No value is checked in this block yet. */
	build->typing.checked_count = 0;

	/* Instruction after instruction. */
	pc = block->start;
	for (index = 0; index < block->insns; index++) {
		error = ir_build_instruction(build, id, pc, &build->rows[(size_t)index * build->flow->words]);
		if (error != 0)
			return error;
		pc += 1U + vm_opcodes[code->words[pc]].operand_count;
	}

	/* A block that falls through ends with a jump of its own. */
	if (vm_jit_ir_opcodes[code->words[block->last]].flow == VM_JIT_FLOW_STEP) {
		error = ir_build_node(build, id, VM_JIT_IR_JUMP, 0, block->last, VM_OP_NOP, &node);
		if (error != 0)
			return error;
	}

	/* The values its end holds. */
	error = ir_build_outs(build, id, &build->flow->live_out[(size_t)found * build->flow->words]);
	if (error != 0)
		return error;

	/* Succeeded: the block is made. */
	return 0;
}

/* Turns one instruction into what it does to the registers and its nodes; before is the set alive before it. */
static int
ir_build_instruction(
	struct ir_build *build,
	uint32_t id,
	uint32_t pc,
	const uint32_t *before)
{
	const uint32_t *words;
	uint32_t opcode;
	uint32_t source;
	uint32_t node;
	uint32_t op;
	int error;

	/* What the instruction becomes. */
	words = build->flow->code->words;
	opcode = words[pc];
	op = vm_jit_ir_opcodes[opcode].op;
	switch (op) {
	case VM_JIT_IR_NOTHING:
		/* A move gives a register another's value; the rest of these has no node at all. */
		if (opcode == VM_OP_MOV) {
			source = build->current[words[pc + 2U]];
			if (source == VM_JIT_IR_NONE)
				return EINVAL;
			build->current[words[pc + 1U]] = source;
		} else if (opcode != VM_OP_NOP) {
			return EINVAL;
		}
		return 0;
	case VM_JIT_IR_JUMP:
		error = ir_build_node(build, id, VM_JIT_IR_JUMP, 0, pc, opcode, &node);
		break;
	case VM_JIT_IR_EMPTY:
	case VM_JIT_IR_INT:
	case VM_JIT_IR_POOL:
		error = ir_build_plain(build, id, pc);
		break;
	default:
		error = ir_build_general(build, id, pc, before);
		break;
	}
	if (error != 0)
		return error;

	/* Succeeded: the instruction is turned. */
	return 0;
}

/* Makes the node of a value the unit itself gives: the empty value, an int32 or a constant. */
static int
ir_build_plain(
	struct ir_build *build,
	uint32_t id,
	uint32_t pc)
{
	const struct vm_jit_ir_opcode *info;
	const uint32_t *words;
	uint32_t opcode;
	uint32_t node;
	int error;

	/* The node. */
	words = build->flow->code->words;
	opcode = words[pc];
	info = &vm_jit_ir_opcodes[opcode];
	error = ir_build_node(build, id, info->op, 0, pc, opcode, &node);
	if (error != 0)
		return error;
	build->graph->nodes[node].repr = VM_JIT_REPR_BOXED;

	/* The int32's bits, or the constant's index; the register is written. */
	if (info->op != VM_JIT_IR_EMPTY)
		build->graph->nodes[node].aux = words[pc + 2U];
	build->current[words[pc + info->result]] = node;

	/* Succeeded: the value is made. */
	return 0;
}

/*
 * Makes the node of any other instruction: its state when it may leave, its
 * arguments, and the results it writes, the second before the first.  A
 * loop's next value is left to the edge block.
 */
static int
ir_build_general(
	struct ir_build *build,
	uint32_t id,
	uint32_t pc,
	const uint32_t *before)
{
	const struct vm_jit_ir_opcode *info;
	const uint32_t *words;
	uint32_t opcode;
	uint32_t state;
	uint32_t count;
	uint32_t operand;
	uint32_t node;
	uint32_t second;
	uint32_t truth;
	int leaves;
	int done;
	int error;

	/* A specialized graph may make typed operations of it instead. */
	if (build->typing.types != NULL) {
		error = ir_build_typed(build, id, pc, before, &done);
		if (error != 0)
			return error;
		if (done)
			return 0;
	}

	/* What it reads, counted. */
	words = build->flow->code->words;
	opcode = words[pc];
	info = &vm_jit_ir_opcodes[opcode];
	count = 0;
	for (operand = 1; operand <= vm_opcodes[opcode].operand_count; operand++) {
		if ((info->reads & (1U << (operand - 1U))) != 0U)
			count++;
	}

	/* And the range's registers. */
	if (info->range != 0U)
		count += words[pc + info->range + 1U];

	/*
	 * The state it leaves with, taken before it writes anything.  In a
	 * specialized graph every instruction done generically that writes a
	 * value has one, whatever its marks.
	 */
	state = VM_JIT_IR_NONE;
	leaves = 0;
	if ((info->marks & IR_LEAVES) != 0U)
		leaves = 1;
	if (build->typing.types != NULL && info->op == VM_JIT_IR_GENERIC && info->result != 0U)
		leaves = 1;
	if (leaves) {
		error = ir_build_state(build, pc, before, &state);
		if (error != 0)
			return error;
	}

	/* A conditional jump of a specialized graph takes a number's truth, made before it. */
	truth = VM_JIT_IR_NONE;
	if (build->typing.types != NULL && info->op == VM_JIT_IR_BRANCH) {
		operand = build->current[words[pc + 1U]];
		if (operand == VM_JIT_IR_NONE)
			return EINVAL;
		error = vm_jit_ir_truth(&build->typing, id, pc, operand, &truth);
		if (error != 0)
			return error;
	}

	/* The node and its arguments. */
	error = ir_build_node(build, id, info->op, count, pc, opcode, &node);
	if (error != 0)
		return error;
	error = ir_build_arguments(build, node, pc);
	if (error != 0)
		return error;
	if (truth != VM_JIT_IR_NONE)
		build->graph->args[build->graph->nodes[node].args] = truth;
	build->graph->nodes[node].state = state;
	if (info->op == VM_JIT_IR_NEXT)
		return 0;

	/* What it writes: the second result, a node of its own, then the first. */
	if (info->result != 0U)
		build->graph->nodes[node].repr = VM_JIT_REPR_BOXED;
	if (info->second != 0U) {
		error = ir_build_node(build, id, VM_JIT_IR_PROJ, 1, pc, opcode, &second);
		if (error != 0)
			return error;
		build->graph->nodes[second].repr = VM_JIT_REPR_BOXED;
		build->graph->nodes[second].aux = 1;
		build->graph->args[build->graph->nodes[second].args] = node;
		build->current[words[pc + info->second]] = second;
	}

	/* The first result is the node's own value. */
	if (info->result != 0U)
		build->current[words[pc + info->result]] = node;

	/* Succeeded: the instruction's nodes are made. */
	return 0;
}

/*
 * Turns an instruction into typed operations when its record allows it: its
 * state, the operations, and the result in its register.  done says whether it
 * did; else the instruction is turned generically.
 */
static int
ir_build_typed(
	struct ir_build *build,
	uint32_t id,
	uint32_t pc,
	const uint32_t *before,
	int *done)
{
	struct vm_jit_ir_plan plan;
	const uint32_t *words;
	uint32_t opcode;
	uint32_t state;
	uint32_t value;
	int error;

	/* Only an instruction done generically may be typed. */
	*done = 0;
	words = build->flow->code->words;
	opcode = words[pc];
	if (vm_jit_ir_opcodes[opcode].op != VM_JIT_IR_GENERIC)
		return 0;
	vm_jit_ir_plan(&build->typing, pc, build->current, &plan);
	if (plan.operation == VM_JIT_IR_NOTHING)
		return 0;

	/* Its state, then its nodes, all leaving to it. */
	error = ir_build_state(build, pc, before, &state);
	if (error != 0)
		return error;
	error = vm_jit_ir_specialize(&build->typing, id, pc, build->current, &plan, state, &value);
	if (error != 0)
		return error;
	build->current[words[pc + vm_jit_ir_opcodes[opcode].result]] = value;

	/* Succeeded: the instruction is typed. */
	*done = 1;
	return 0;
}

/* Writes a node's arguments: the registers its operands read, then those of its range. */
static int
ir_build_arguments(
	struct ir_build *build,
	uint32_t node,
	uint32_t pc)
{
	const struct vm_jit_ir_opcode *info;
	const uint32_t *words;
	uint32_t operand;
	uint32_t index;
	uint32_t first;
	uint32_t count;
	uint32_t value;
	uint32_t place;

	/* The operands in their order. */
	words = build->flow->code->words;
	info = &vm_jit_ir_opcodes[words[pc]];
	place = build->graph->nodes[node].args;
	for (operand = 1; operand <= vm_opcodes[words[pc]].operand_count; operand++) {
		if ((info->reads & (1U << (operand - 1U))) == 0U)
			continue;
		value = build->current[words[pc + operand]];
		if (value == VM_JIT_IR_NONE)
			return EINVAL;
		build->graph->args[place] = value;
		place++;
	}

	/* The range's registers. */
	if (info->range == 0U)
		return 0;
	first = words[pc + info->range];
	count = words[pc + info->range + 1U];
	for (index = 0; index < count; index++) {
		value = build->current[first + index];
		if (value == VM_JIT_IR_NONE)
			return EINVAL;
		build->graph->args[place] = value;
		place++;
	}

	/* Succeeded: the arguments are written. */
	return 0;
}

/* Makes the state before an instruction: the values of the registers alive there, in rising order. */
static int
ir_build_state(
	struct ir_build *build,
	uint32_t pc,
	const uint32_t *before,
	uint32_t *state)
{
	struct vm_jit_ir_entry *entry;
	uint32_t registers;
	uint32_t count;
	uint32_t reg;
	uint32_t place;
	int alive;
	int error;

	/* Its room. */
	count = ir_set_count(before, build->flow->words);
	error = vm_jit_ir_add_state(build->graph, pc, count, state);
	if (error != 0)
		return error;

	/* Its registers, each with its value. */
	registers = build->flow->code->register_count;
	place = build->graph->states[*state].first;
	for (reg = 0; reg < registers; reg++) {
		alive = vm_jit_ir_set_has(before, reg);
		if (!alive)
			continue;
		if (build->current[reg] == VM_JIT_IR_NONE)
			return EINVAL;
		entry = &build->graph->entries[place];
		entry->reg = reg;
		entry->value = build->current[reg];
		place++;
	}

	/* Succeeded: the state is made. */
	return 0;
}

/*
 * Fills the block on the edge a for-in or for-of loop goes on: the loop's
 * next value when it is alive beyond, then a jump.
 */
static int
ir_build_edge(
	struct ir_build *build,
	uint32_t id)
{
	const struct vm_jit_flow_block *block;
	const uint32_t *words;
	const uint32_t *live;
	uint32_t found;
	uint32_t next;
	uint32_t pred;
	uint32_t pc;
	uint32_t reg;
	uint32_t node;
	uint32_t last;
	int alive;
	int error;

	/* The loop's instruction, and what is alive where it goes on. */
	found = build->graph->blocks[id].flow;
	block = &build->flow->blocks[found];
	pc = block->last;
	words = build->flow->code->words;
	next = build->graph->blocks[id].succ[0];
	found = build->graph->blocks[next].flow;
	live = &build->flow->live_in[(size_t)found * build->flow->words];

	/* The next value, the second meaning of the loop's node. */
	reg = words[pc + vm_jit_ir_opcodes[words[pc]].result];
	alive = vm_jit_ir_set_has(live, reg);
	if (alive) {
		error = ir_build_node(build, id, VM_JIT_IR_PROJ, 1, pc, words[pc], &node);
		if (error != 0)
			return error;
		pred = build->graph->preds[build->graph->blocks[id].preds];
		last = build->graph->blocks[pred].last;
		build->graph->nodes[node].repr = VM_JIT_REPR_BOXED;
		build->graph->args[build->graph->nodes[node].args] = last;
		build->current[reg] = node;
	}

	/* The jump on, and the registers the edge ends with. */
	error = ir_build_node(build, id, VM_JIT_IR_JUMP, 0, pc, VM_OP_NOP, &node);
	if (error != 0)
		return error;
	error = ir_build_outs(build, id, live);
	if (error != 0)
		return error;

	/* Succeeded: the edge block is made. */
	return 0;
}

/* Keeps the list of the registers of a set and their values at a block's end. */
static int
ir_build_outs(
	struct ir_build *build,
	uint32_t id,
	const uint32_t *set)
{
	struct vm_jit_ir_entry *entry;
	uint32_t registers;
	uint32_t count;
	uint32_t reg;
	uint32_t place;
	int alive;
	int error;

	/* Its room. */
	count = ir_set_count(set, build->flow->words);
	error = vm_jit_ir_add_outs(build->graph, id, count);
	if (error != 0)
		return error;

	/* The registers in rising order. */
	registers = build->flow->code->register_count;
	place = build->graph->blocks[id].outs;
	for (reg = 0; reg < registers; reg++) {
		alive = vm_jit_ir_set_has(set, reg);
		if (!alive)
			continue;
		if (build->current[reg] == VM_JIT_IR_NONE)
			return EINVAL;
		entry = &build->graph->entries[place];
		entry->reg = reg;
		entry->value = build->current[reg];
		place++;
	}

	/* Succeeded: the list is kept. */
	return 0;
}

/* Adds a node of an instruction, or of none when pc is NONE and opcode NOP, at a block's end. */
static int
ir_build_node(
	struct ir_build *build,
	uint32_t id,
	uint32_t op,
	uint32_t arg_count,
	uint32_t pc,
	uint32_t opcode,
	uint32_t *node)
{
	int error;

	/* The node. */
	error = vm_jit_ir_add_node(build->graph, id, op, arg_count, node);
	if (error != 0)
		return error;

	/* What it is the node of. */
	build->graph->nodes[*node].pc = pc;
	build->graph->nodes[*node].opcode = opcode;

	/* Succeeded: the node is added. */
	return 0;
}

/* Gives the loops' phis their arguments, now that every block has its end. */
static int
ir_build_loop_phis(
	struct ir_build *build)
{
	struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *phi;
	uint32_t id;
	uint32_t node;
	uint32_t edge;
	uint32_t pred;
	uint32_t value;

	/* The phis stand first in each block; those without arguments are a loop's. */
	graph = build->graph;
	for (id = 1; id < graph->block_count; id++) {
		for (node = graph->blocks[id].first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
			phi = &graph->nodes[node];
			if (phi->op != VM_JIT_IR_PHI)
				break;
			if (graph->args[phi->args] != VM_JIT_IR_NONE)
				continue;
			for (edge = 0; edge < phi->arg_count; edge++) {
				pred = graph->preds[graph->blocks[id].preds + edge];
				value = ir_out_value(graph, pred, phi->aux);
				if (value == VM_JIT_IR_NONE)
					return EINVAL;
				graph->args[phi->args + edge] = value;
			}
		}
	}

	/* Succeeded: the phis have their arguments. */
	return 0;
}

/*
 * Takes out the phis that stand for one value besides themselves, and writes
 * that value wherever they were used.  The phis are gone over from the front
 * and from the back in turn until nothing changes.  A phi whose one value is
 * typed stays: the instructions that used it were specialized while it was
 * boxed, and the typing of the phis gives it that value's kind and folds or
 * converts their checks.
 */
static int
ir_build_trivial_phis(
	struct ir_build *build)
{
	struct vm_jit_ir *graph;
	uint32_t *forward;
	uint32_t *phis;
	uint32_t count;
	uint32_t index;
	uint32_t node;
	uint32_t pass;
	uint32_t place;
	uint32_t value;
	int changed;
	int error;

	/* Every value stands for itself at first. */
	graph = build->graph;
	forward = wb_arena_alloc(&build->arena, (size_t)graph->node_count * sizeof(*forward));
	if (forward == NULL)
		return ENOMEM;
	phis = wb_arena_alloc(&build->arena, (size_t)graph->node_count * sizeof(*phis));
	if (phis == NULL)
		return ENOMEM;
	count = 0;
	for (node = 0; node < graph->node_count; node++) {
		forward[node] = node;
		if (graph->nodes[node].op == VM_JIT_IR_PHI) {
			phis[count] = node;
			count++;
		}
	}

	/* Passes over the phis, forth and back, while one goes. */
	changed = 1;
	for (pass = 0; changed != 0; pass++) {
		changed = 0;
		for (index = 0; index < count; index++) {
			place = index;
			if ((pass & 1U) != 0U)
				place = count - 1U - index;
			node = phis[place];
			if (forward[node] != node)
				continue;
			error = ir_build_phi_value(graph, forward, node, &value);
			if (error != 0)
				return error;
			if (value == node || graph->nodes[value].repr != VM_JIT_REPR_BOXED)
				continue;
			forward[node] = value;
			vm_jit_ir_unlink(graph, node);
			changed = 1;
		}
	}

	/* Every argument, state and end of a block gets the value that stays. */
	for (index = 0; index < graph->arg_count; index++) {
		if (graph->args[index] != VM_JIT_IR_NONE)
			graph->args[index] = ir_resolve(forward, graph->args[index]);
	}
	for (index = 0; index < graph->entry_count; index++) {
		if (graph->entries[index].value != VM_JIT_IR_NONE)
			graph->entries[index].value = ir_resolve(forward, graph->entries[index].value);
	}

	/* Succeeded: the needless phis are gone. */
	return 0;
}

/*
 * The value a phi stands for: the only one its arguments give besides
 * itself, or itself when they give more.  A phi of nothing but itself cannot
 * be reached.
 */
static int
ir_build_phi_value(
	const struct vm_jit_ir *graph,
	uint32_t *forward,
	uint32_t phi,
	uint32_t *value)
{
	const struct vm_jit_ir_node *node;
	uint32_t edge;
	uint32_t argument;
	uint32_t same;

	/* The arguments, as what they stand for now. */
	node = &graph->nodes[phi];
	same = VM_JIT_IR_NONE;
	for (edge = 0; edge < node->arg_count; edge++) {
		argument = ir_resolve(forward, graph->args[node->args + edge]);
		if (argument == phi)
			continue;
		if (same == VM_JIT_IR_NONE) {
			same = argument;
		} else if (argument != same) {
			*value = phi;
			return 0;
		}
	}
	if (same == VM_JIT_IR_NONE)
		return EINVAL;

	/* Succeeded: the one value. */
	*value = same;
	return 0;
}

/* Follows what a value stands for, shortening the way as it goes. */
static uint32_t
ir_resolve(
	uint32_t *forward,
	uint32_t value)
{
	/* To the value that stands for itself. */
	while (forward[value] != value) {
		forward[value] = forward[forward[value]];
		value = forward[value];
	}

	/* Succeeded: the value that stays. */
	return value;
}

/* Gives a register's value at a block's end, NONE when it is not in the block's list. */
static uint32_t
ir_out_value(
	const struct vm_jit_ir *graph,
	uint32_t block,
	uint32_t reg)
{
	const struct vm_jit_ir_entry *entry;
	uint32_t low;
	uint32_t high;
	uint32_t middle;

	/* The list is in rising order of the registers: a binary search. */
	low = graph->blocks[block].outs;
	high = low + graph->blocks[block].out_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		entry = &graph->entries[middle];
		if (entry->reg == reg)
			return entry->value;
		if (entry->reg < reg)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Not alive there. */
	return VM_JIT_IR_NONE;
}

/* Counts the registers of a set. */
static uint32_t
ir_set_count(
	const uint32_t *set,
	uint32_t words)
{
	uint32_t index;
	uint32_t bits;
	uint32_t count;

	/* Word by word, one bit at a time. */
	count = 0;
	for (index = 0; index < words; index++) {
		for (bits = set[index]; bits != 0U; bits &= bits - 1U)
			count++;
	}

	/* Succeeded: how many there are. */
	return count;
}
