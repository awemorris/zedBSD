/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The walk of a graph beside its unit's instructions.
 *
 * Nothing is computed: each register and each node holds a mark that says
 * which value it is, and both are moved along the same path, the registers by
 * the instructions' words and the nodes by the graph.  At every node, its
 * arguments, its state and the values kept at each block's end have to carry
 * the marks of the registers they stand for.  A wrong argument of a phi, an
 * old value used, a wrong move, two results in the wrong order, an old value
 * at the end of a loop and a register taken for dead are seen; a mistake of
 * the opcodes' table itself is not, for both sides read it.
 *
 * The walk goes through every edge of the graph: each run starts at the entry,
 * goes by the shortest way to the first edge nothing has gone along and on
 * from there, taking at each branch the way taken less often.
 *
 * The graph must have passed the ids and edges of vm_jit_ir_verify: the walk
 * follows them.
 */

#include "vm/jit/ir.h"
#include "vm/bytecode.h"

#include <errno.h>
#include <string.h>

/* The registers of one word of a set. */
#define IR_WALK_BITS		32U

/* The instructions one run goes along at least, and as many of the graph's as that times this. */
#define IR_WALK_RUN_LEAST	256U
#define IR_WALK_RUN_TIMES	2U

/*
 * A mark: its kind above, then an instruction's offset and how often it has
 * been passed, or a register, an immediate or a constant's index, and which
 * of the instruction's results.
 */
#define IR_WALK_DEAD		((uint64_t)0)
#define IR_WALK_ENTRY		((uint64_t)1 << 60)
#define IR_WALK_UNDEFINED	((uint64_t)2 << 60)
#define IR_WALK_EMPTY		((uint64_t)3 << 60)
#define IR_WALK_INT		((uint64_t)4 << 60)
#define IR_WALK_POOL		((uint64_t)5 << 60)
#define IR_WALK_RESULT		((uint64_t)6 << 60)
#define IR_WALK_PC_SHIFT	25
#define IR_WALK_PASS_SHIFT	1
#define IR_WALK_PASS_MASK	0xffffffU

/* What one walk of a graph works with. */
struct ir_walk {
	const struct vm_jit_ir *graph;
	const struct vm_jit_flow *flow;
	const struct vm_code *code;
	struct vm_jit_ir_report *report;
	struct wb_arena arena;
	uint64_t *registers;	/* by register: the mark it holds */
	uint64_t *values;	/* by node: the mark of its value */
	uint64_t *phis;		/* the marks a block's phis take together */
	uint32_t *passes;	/* by offset: how often the instruction has been passed */
	uint32_t *taken;	/* by block and successor: how often the edge was taken */
	uint32_t *way_block;	/* by block: the block and successor that reached it first from the entry */
	uint32_t *way_edge;
	uint32_t *queue;
	uint32_t *forced;	/* by block: the successor the run has to take, else NONE */
	uint32_t *rows;		/* the registers alive before each instruction of the flow block rows_of */
	uint32_t rows_of;
	uint32_t edges;		/* the edges of the graph, and those gone along */
	uint32_t gone;
	uint32_t steps;		/* the instructions gone along in all runs */
	uint32_t run_most;	/* the instructions of one run */
};

static int ir_walk_room(struct ir_walk *walk);
static void ir_walk_ways(struct ir_walk *walk);
static int ir_walk_aim(struct ir_walk *walk);
static void ir_walk_run(struct ir_walk *walk);
static void ir_walk_entry(struct ir_walk *walk);
static uint32_t ir_walk_phis(struct ir_walk *walk, uint32_t block, uint32_t came, uint32_t edge);
static uint32_t ir_walk_pred_place(const struct vm_jit_ir *graph, uint32_t block, uint32_t came, uint32_t edge);
static void ir_walk_next_block(struct ir_walk *walk, uint32_t block, uint32_t node);
static void ir_walk_body(struct ir_walk *walk, uint32_t block, uint32_t node);
static uint32_t ir_walk_instruction(struct ir_walk *walk, uint32_t block, uint32_t pc, uint32_t node);
static uint32_t ir_walk_value_instruction(struct ir_walk *walk, uint32_t block, uint32_t pc, uint32_t node);
static uint32_t ir_walk_general(struct ir_walk *walk, uint32_t block, uint32_t pc, uint32_t node, int listed);
static uint32_t ir_walk_reads(const struct ir_walk *walk, uint32_t pc, uint32_t index);
static uint32_t ir_walk_reads_count(const struct ir_walk *walk, uint32_t pc);
static void ir_walk_uses(struct ir_walk *walk, uint32_t block, uint32_t pc, uint32_t node);
static void ir_walk_state(struct ir_walk *walk, uint32_t block, uint32_t node);
static void ir_walk_outs(struct ir_walk *walk, uint32_t block);
static void ir_walk_kill(struct ir_walk *walk, const uint32_t *alive);
static int ir_walk_listed(struct ir_walk *walk, uint32_t block, uint32_t node, uint32_t op, uint32_t pc, uint32_t opcode);
static uint64_t ir_walk_result(const struct ir_walk *walk, uint32_t pc, uint32_t result);
static uint64_t ir_walk_value(uint32_t op, uint32_t aux);
static void ir_walk_violation(struct ir_walk *walk, uint32_t rule, uint32_t block, uint32_t node, uint32_t pc);

/*
 * Walks a graph as the builder made it, adding what does not agree to the
 * report, which the caller has zeroed, and the edges no run went along to its
 * unwalked count.  A graph a pass has changed is left alone.  Returns 0, or
 * ENOMEM.
 */
int
vm_jit_ir_walk(
	const struct vm_jit_ir *graph,
	struct vm_jit_ir_report *report)
{
	struct ir_walk walk;
	int aimed;
	int error;

	/* A changed graph no longer matches the instructions one for one. */
	if (graph->fresh == 0U)
		return 0;

	/* The walk's room. */
	memset(&walk, 0, sizeof(walk));
	walk.graph = graph;
	walk.flow = graph->flow;
	walk.code = graph->flow->code;
	walk.report = report;
	walk.rows_of = VM_JIT_IR_NONE;
	wb_arena_init(&walk.arena, 0);
	error = ir_walk_room(&walk);
	if (error != 0) {
		wb_arena_release(&walk.arena);
		return error;
	}

	/* Run after run, until every edge is gone along or the walk has done its share. */
	ir_walk_ways(&walk);
	while (walk.steps < VM_JIT_IR_WALK_MOST && walk.gone < walk.edges) {
		aimed = ir_walk_aim(&walk);
		if (!aimed)
			break;
		ir_walk_run(&walk);
	}

	/* What no run went along is reported, not counted as wrong. */
	report->unwalked += walk.edges - walk.gone;
	wb_arena_release(&walk.arena);

	/* Succeeded: the graph is walked. */
	return 0;
}

/* Takes the walk's room, and counts the graph's edges and a run's instructions. */
static int
ir_walk_room(
	struct ir_walk *walk)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *block;
	size_t blocks;
	size_t nodes;
	size_t registers;
	size_t words;
	size_t rows;
	uint32_t id;
	uint32_t instructions;

	/* One more of the nodes, registers and rows than there are, so that none is of no size. */
	graph = walk->graph;
	blocks = (size_t)graph->block_count;
	nodes = (size_t)graph->node_count + 1U;
	registers = (size_t)walk->code->register_count + 1U;
	words = (size_t)walk->code->word_count;
	rows = (size_t)walk->flow->insns_most * walk->flow->words + 1U;
	walk->registers = wb_arena_alloc(&walk->arena, registers * sizeof(*walk->registers));
	walk->values = wb_arena_alloc(&walk->arena, nodes * sizeof(*walk->values));
	walk->phis = wb_arena_alloc(&walk->arena, nodes * sizeof(*walk->phis));
	walk->passes = wb_arena_alloc(&walk->arena, words * sizeof(*walk->passes));
	walk->taken = wb_arena_alloc(&walk->arena, 2U * blocks * sizeof(*walk->taken));
	walk->way_block = wb_arena_alloc(&walk->arena, blocks * sizeof(*walk->way_block));
	walk->way_edge = wb_arena_alloc(&walk->arena, blocks * sizeof(*walk->way_edge));
	walk->queue = wb_arena_alloc(&walk->arena, blocks * sizeof(*walk->queue));
	walk->forced = wb_arena_alloc(&walk->arena, blocks * sizeof(*walk->forced));
	walk->rows = wb_arena_alloc(&walk->arena, rows * sizeof(*walk->rows));
	if (walk->registers == NULL || walk->values == NULL || walk->phis == NULL || walk->passes == NULL ||
	    walk->taken == NULL || walk->way_block == NULL || walk->way_edge == NULL || walk->queue == NULL ||
	    walk->forced == NULL || walk->rows == NULL)
		return ENOMEM;

	/* No instruction passed and no edge taken yet. */
	memset(walk->passes, 0, words * sizeof(*walk->passes));
	memset(walk->taken, 0, 2U * blocks * sizeof(*walk->taken));

	/* The edges, and the instructions of the graph's blocks. */
	instructions = 0;
	for (id = 0; id < graph->block_count; id++) {
		block = &graph->blocks[id];
		walk->edges += block->succ_count;
		if (block->kind == VM_JIT_IR_BLOCK_BODY)
			instructions += walk->flow->blocks[block->flow].insns;
	}

	/* The longest one run goes. */
	walk->run_most = IR_WALK_RUN_TIMES * instructions;
	if (walk->run_most < IR_WALK_RUN_LEAST)
		walk->run_most = IR_WALK_RUN_LEAST;

	/* Succeeded: the room is taken. */
	return 0;
}

/* Remembers, for each block, the edge that reaches it first from the entry, breadth first. */
static void
ir_walk_ways(
	struct ir_walk *walk)
{
	const struct vm_jit_ir *graph;
	uint32_t head;
	uint32_t tail;
	uint32_t block;
	uint32_t next;
	uint32_t edge;

	/* No block is reached yet. */
	graph = walk->graph;
	for (block = 0; block < graph->block_count; block++)
		walk->way_block[block] = VM_JIT_IR_NONE;

	/* Each block in the order it is first reached, from the entry. */
	walk->queue[0] = 0;
	tail = 1;
	for (head = 0; head < tail; head++) {
		block = walk->queue[head];

		/* The blocks after it not reached before. */
		for (edge = 0; edge < graph->blocks[block].succ_count; edge++) {
			next = graph->blocks[block].succ[edge];
			if (next == 0U || walk->way_block[next] != VM_JIT_IR_NONE)
				continue;
			walk->way_block[next] = block;
			walk->way_edge[next] = edge;
			walk->queue[tail] = next;
			tail++;
		}
	}
}

/*
 * Sets the next run's way: to the first edge, in the order of the blocks and
 * successors, that nothing has gone along.  Returns 0 when no such edge is
 * reached from the entry.
 */
static int
ir_walk_aim(
	struct ir_walk *walk)
{
	const struct vm_jit_ir *graph;
	uint32_t block;
	uint32_t edge;
	uint32_t up;

	/* The blocks, then their successors. */
	graph = walk->graph;
	for (block = 0; block < graph->block_count; block++) {
		for (edge = 0; edge < graph->blocks[block].succ_count; edge++) {
			/* Only an edge not gone along, from a block the entry reaches. */
			if (walk->taken[2U * block + edge] != 0U)
				continue;
			if (block != 0U && walk->way_block[block] == VM_JIT_IR_NONE)
				continue;

			/* The edge itself, then the way to its block. */
			memset(walk->forced, 0xff, (size_t)graph->block_count * sizeof(*walk->forced));
			walk->forced[block] = edge;
			for (up = block; up != 0U; up = walk->way_block[up])
				walk->forced[walk->way_block[up]] = walk->way_edge[up];

			return 1;
		}
	}

	/* Every edge the entry reaches is gone along. */
	return 0;
}

/* Goes from the entry until the code ends or the run has done its share. */
static void
ir_walk_run(
	struct ir_walk *walk)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *block;
	uint32_t current;
	uint32_t came;
	uint32_t edge;
	uint32_t node;
	uint32_t begin;

	/* From the entry's values. */
	graph = walk->graph;
	begin = walk->steps;
	ir_walk_entry(walk);

	/* Block after block along the edges taken. */
	current = 0;
	edge = 0;
	for (;;) {
		/* The code leaves here. */
		block = &graph->blocks[current];
		if (block->succ_count == 0U)
			return;

		/* The run's share is done; the entry's edge is always gone along. */
		if (current != 0U && (walk->steps >= VM_JIT_IR_WALK_MOST || walk->steps - begin >= walk->run_most))
			return;

		/* The way taken: the one asked for, else the one taken less often, else the first. */
		edge = 0;
		if (block->succ_count == 2U) {
			if (walk->forced[current] != VM_JIT_IR_NONE) {
				edge = walk->forced[current];
				walk->forced[current] = VM_JIT_IR_NONE;
			} else if (walk->taken[2U * current + 1U] < walk->taken[2U * current]) {
				edge = 1;
			}
		}

		/* The edge is gone along. */
		if (walk->taken[2U * current + edge] == 0U)
			walk->gone++;
		walk->taken[2U * current + edge]++;

		/* Into the next block: its phis together, then its instructions. */
		came = current;
		current = block->succ[edge];
		node = ir_walk_phis(walk, current, came, edge);
		if (graph->blocks[current].kind == VM_JIT_IR_BLOCK_EDGE)
			ir_walk_next_block(walk, current, node);
		else
			ir_walk_body(walk, current, node);

		/* The values its end keeps. */
		ir_walk_outs(walk, current);
	}
}

/*
 * The registers and values at the entry: what is alive at the root holds what
 * the frame has at the entry, or undefined when only the call enters the root
 * and the register is no parameter.  Block 0's nodes carry what they say.
 */
static void
ir_walk_entry(
	struct ir_walk *walk)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	const struct vm_code *code;
	const uint32_t *live;
	uint32_t root;
	uint32_t reg;
	uint32_t node;
	uint32_t alive;
	int parameter;
	int single;

	/* Every register dead and every value unknown. */
	graph = walk->graph;
	code = walk->code;
	memset(walk->values, 0, (size_t)graph->node_count * sizeof(*walk->values));
	memset(walk->registers, 0, (size_t)code->register_count * sizeof(*walk->registers));

	/* Whether only the call enters the root. */
	root = graph->blocks[0].succ[0];
	live = &walk->flow->live_in[(size_t)graph->blocks[root].flow * walk->flow->words];
	single = 0;
	if (graph->entry_kind == VM_JIT_IR_ENTRY_CALL && graph->blocks[root].pred_count == 1U)
		single = 1;

	/* What the frame holds there. */
	for (reg = 0; reg < code->register_count; reg++) {
		alive = live[reg / IR_WALK_BITS] & (1U << (reg % IR_WALK_BITS));
		if (alive == 0U)
			continue;

		/* A parameter, or the arguments object's register, is given by the call. */
		parameter = 0;
		if (reg < code->parameter_count)
			parameter = 1;
		if ((code->flags & VM_CODE_ARGUMENTS) != 0U && reg == code->arguments_register)
			parameter = 1;

		/* Else undefined, when the call alone enters. */
		walk->registers[reg] = IR_WALK_UNDEFINED;
		if (!single || parameter)
			walk->registers[reg] = IR_WALK_ENTRY | reg;
	}

	/* The entry's values, and the jump that ends it. */
	for (node = graph->blocks[0].first; node != VM_JIT_IR_NONE; node = made->next) {
		made = &graph->nodes[node];
		if (made->op == VM_JIT_IR_ENTRY)
			walk->values[node] = IR_WALK_ENTRY | made->aux;
		else if (made->op == VM_JIT_IR_UNDEFINED)
			walk->values[node] = IR_WALK_UNDEFINED;
		else if (made->op != VM_JIT_IR_JUMP)
			ir_walk_violation(walk, VM_JIT_IR_RULE_LIST, 0, node, made->pc);
	}

	/* The values its end keeps. */
	ir_walk_outs(walk, 0);
}

/*
 * Gives a block's phis the values of the edge taken, all at once, and checks
 * that each agrees with its register.  Returns the first node after them.
 */
static uint32_t
ir_walk_phis(
	struct ir_walk *walk,
	uint32_t block,
	uint32_t came,
	uint32_t edge)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	uint32_t place;
	uint32_t node;
	uint32_t count;
	uint32_t index;
	uint64_t mark;

	/* Which argument comes along this edge. */
	graph = walk->graph;
	place = ir_walk_pred_place(graph, block, came, edge);

	/* Every phi reads before any is written. */
	count = 0;
	for (node = graph->blocks[block].first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
		made = &graph->nodes[node];
		if (made->op != VM_JIT_IR_PHI)
			break;

		/* The value this edge brings. */
		mark = IR_WALK_DEAD;
		if (place < made->arg_count)
			mark = walk->values[graph->args[made->args + place]];
		walk->phis[count] = mark;
		count++;
	}

	/* Then every phi is written, and agrees with its register. */
	index = 0;
	for (node = graph->blocks[block].first; index < count; node = graph->nodes[node].next) {
		made = &graph->nodes[node];
		walk->values[node] = walk->phis[index];
		index++;
		if (made->aux >= walk->code->register_count || walk->registers[made->aux] != walk->values[node])
			ir_walk_violation(walk, VM_JIT_IR_RULE_PHI, block, node, made->pc);
	}

	return node;
}

/*
 * Gives the place of an edge among a block's edges in: of the edges from the
 * block it comes from, the one that is as many along as that block's
 * successors before it that lead here.
 */
static uint32_t
ir_walk_pred_place(
	const struct vm_jit_ir *graph,
	uint32_t block,
	uint32_t came,
	uint32_t edge)
{
	const struct vm_jit_ir_block *made;
	uint32_t skip;
	uint32_t index;

	/* The successors before it that lead here too. */
	skip = 0;
	for (index = 0; index < edge; index++) {
		if (graph->blocks[came].succ[index] == block)
			skip++;
	}

	/* As many of the block's edges from the same one are passed by. */
	made = &graph->blocks[block];
	for (index = 0; index < made->pred_count; index++) {
		if (graph->preds[made->preds + index] != came)
			continue;
		if (skip == 0U)
			break;
		skip--;
	}

	return index;
}

/*
 * The edge on which a for-in or for-of loop goes on: its next value is
 * written into the step's register, and the value the edge's node takes of
 * the step is that one.
 */
static void
ir_walk_next_block(
	struct ir_walk *walk,
	uint32_t block,
	uint32_t node)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	const struct vm_jit_ir_opcode *info;
	uint32_t pc;
	uint32_t reg;
	uint64_t mark;

	/* The step's next value goes into its register. */
	graph = walk->graph;
	pc = graph->blocks[block].pc;
	info = &vm_jit_ir_opcodes[walk->code->words[pc]];
	reg = walk->code->words[pc + info->result];
	mark = ir_walk_result(walk, pc, 0);
	walk->registers[reg] = mark;

	/* The value's node, there when the register is alive past here. */
	if (node != VM_JIT_IR_NONE) {
		made = &graph->nodes[node];
		if (made->op == VM_JIT_IR_PROJ && made->aux == 0U) {
			walk->values[node] = mark;
			node = made->next;
		}
	}

	/* Nothing but the jump is left. */
	if (node == VM_JIT_IR_NONE || graph->nodes[node].op != VM_JIT_IR_JUMP)
		ir_walk_violation(walk, VM_JIT_IR_RULE_LIST, block, node, pc);
}

/* Goes along a block's instructions, its nodes beside them, and the jump after one that falls into the next block. */
static void
ir_walk_body(
	struct ir_walk *walk,
	uint32_t block,
	uint32_t node)
{
	const struct vm_jit_flow *flow;
	const struct vm_jit_flow_block *bytes;
	const uint32_t *alive;
	uint32_t flow_block;
	uint32_t pc;
	uint32_t next;
	uint32_t index;
	uint32_t opcode;

	/* What is alive before each of the block's instructions. */
	flow = walk->flow;
	flow_block = walk->graph->blocks[block].flow;
	bytes = &flow->blocks[flow_block];
	if (walk->rows_of != flow_block) {
		vm_jit_flow_before(flow, flow_block, walk->rows);
		walk->rows_of = flow_block;
	}

	/* The instructions in their order. */
	index = 0;
	for (pc = bytes->start; pc < bytes->end; pc = next) {
		opcode = walk->code->words[pc];
		next = pc + 1U + vm_opcodes[opcode].operand_count;
		walk->steps++;
		if (walk->passes[pc] < IR_WALK_PASS_MASK)
			walk->passes[pc]++;
		node = ir_walk_instruction(walk, block, pc, node);

		/* What is dead before the next instruction. */
		index++;
		if (next < bytes->end)
			alive = &walk->rows[(size_t)index * flow->words];
		else
			alive = &flow->live_out[(size_t)flow_block * flow->words];
		ir_walk_kill(walk, alive);
	}

	/* A block that falls into the next one has a jump of its own. */
	if (vm_jit_ir_opcodes[walk->code->words[bytes->last]].flow != VM_JIT_FLOW_STEP)
		return;
	if (node == VM_JIT_IR_NONE || walk->graph->nodes[node].op != VM_JIT_IR_JUMP)
		ir_walk_violation(walk, VM_JIT_IR_RULE_LIST, block, node, bytes->last);
}

/* One instruction, beside the node of it when it has one.  Returns the next node. */
static uint32_t
ir_walk_instruction(
	struct ir_walk *walk,
	uint32_t block,
	uint32_t pc,
	uint32_t node)
{
	const struct vm_jit_ir_opcode *info;
	const uint32_t *words;
	uint32_t count;
	uint32_t index;
	uint32_t reg;
	int listed;

	/* What it reads must be alive. */
	words = walk->code->words;
	info = &vm_jit_ir_opcodes[words[pc]];
	count = ir_walk_reads_count(walk, pc);
	for (index = 0; index < count; index++) {
		reg = ir_walk_reads(walk, pc, index);
		if (walk->registers[reg] == IR_WALK_DEAD)
			ir_walk_violation(walk, VM_JIT_IR_RULE_LIVE, block, node, pc);
	}

	/* A move and a no-operation have no node. */
	if (info->op == VM_JIT_IR_NOTHING) {
		if (words[pc] == VM_OP_MOV)
			walk->registers[words[pc + 1U]] = walk->registers[words[pc + 2U]];

		return node;
	}

	/* A value the words say whole. */
	if (info->op == VM_JIT_IR_EMPTY || info->op == VM_JIT_IR_INT || info->op == VM_JIT_IR_POOL)
		return ir_walk_value_instruction(walk, block, pc, node);

	/* Any other, its node looked for first. */
	listed = ir_walk_listed(walk, block, node, info->op, pc, words[pc]);
	return ir_walk_general(walk, block, pc, node, listed);
}

/* An instruction whose value is in its words: the register gets it from them, the node from itself. */
static uint32_t
ir_walk_value_instruction(
	struct ir_walk *walk,
	uint32_t block,
	uint32_t pc,
	uint32_t node)
{
	const struct vm_jit_ir_opcode *info;
	const struct vm_jit_ir_node *made;
	const uint32_t *words;
	uint32_t aux;
	int listed;

	/* The register, from the words. */
	words = walk->code->words;
	info = &vm_jit_ir_opcodes[words[pc]];
	aux = 0;
	if (info->op != VM_JIT_IR_EMPTY)
		aux = words[pc + 2U];
	walk->registers[words[pc + info->result]] = ir_walk_value(info->op, aux);

	/* The node, from what it says itself. */
	listed = ir_walk_listed(walk, block, node, info->op, pc, words[pc]);
	if (!listed)
		return node;
	made = &walk->graph->nodes[node];
	walk->values[node] = ir_walk_value(made->op, made->aux);

	return made->next;
}

/* Any other instruction: its arguments and state are checked, then its results are given their marks. */
static uint32_t
ir_walk_general(
	struct ir_walk *walk,
	uint32_t block,
	uint32_t pc,
	uint32_t node,
	int listed)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_opcode *info;
	const struct vm_jit_ir_node *made;
	const uint32_t *words;
	uint32_t instruction;
	uint32_t next;
	uint64_t mark;
	int proj;

	/* What the node uses, before anything is written. */
	graph = walk->graph;
	words = walk->code->words;
	info = &vm_jit_ir_opcodes[words[pc]];
	instruction = node;
	next = node;
	if (listed) {
		ir_walk_uses(walk, block, pc, node);
		ir_walk_state(walk, block, node);
		next = graph->nodes[node].next;
	}

	/* A for-in or for-of step writes on the edge it goes on. */
	if (info->flow == VM_JIT_FLOW_NEXT)
		return next;

	/* The second result first, taken by a node of its own. */
	if (info->second != 0U) {
		mark = ir_walk_result(walk, pc, 1);
		walk->registers[words[pc + info->second]] = mark;

		/* Whether the next node takes it of this one. */
		proj = 0;
		if (next != VM_JIT_IR_NONE) {
			made = &graph->nodes[next];
			if (made->op == VM_JIT_IR_PROJ && made->aux == 1U && made->arg_count == 1U &&
			    graph->args[made->args] == instruction)
				proj = 1;
		}

		/* Its value, or the node is missing. */
		if (proj) {
			walk->values[next] = mark;
			next = graph->nodes[next].next;
		} else {
			ir_walk_violation(walk, VM_JIT_IR_RULE_LIST, block, next, pc);
		}
	}

	/* The first result is the node's own value. */
	if (info->result != 0U) {
		mark = ir_walk_result(walk, pc, 0);
		walk->registers[words[pc + info->result]] = mark;
		if (listed)
			walk->values[instruction] = mark;
	}

	return next;
}

/* Gives the register of an instruction's read number index: its operands in their order, then its range. */
static uint32_t
ir_walk_reads(
	const struct ir_walk *walk,
	uint32_t pc,
	uint32_t index)
{
	const struct vm_jit_ir_opcode *info;
	const uint32_t *words;
	uint32_t operand;

	/* The operands it reads, counted down to the one asked for. */
	words = walk->code->words;
	info = &vm_jit_ir_opcodes[words[pc]];
	for (operand = 1; operand <= VM_OPERANDS_MAX; operand++) {
		if ((info->reads & (1U << (operand - 1U))) == 0U)
			continue;
		if (index == 0U)
			return words[pc + operand];
		index--;
	}

	/* Past them, the range's registers. */
	return words[pc + info->range] + index;
}

/* Counts the registers an instruction reads. */
static uint32_t
ir_walk_reads_count(
	const struct ir_walk *walk,
	uint32_t pc)
{
	const struct vm_jit_ir_opcode *info;
	uint32_t count;
	uint32_t bits;

	/* One for each operand read. */
	info = &vm_jit_ir_opcodes[walk->code->words[pc]];
	count = 0;
	for (bits = info->reads; bits != 0U; bits >>= 1) {
		if ((bits & 1U) != 0U)
			count++;
	}

	/* And the range's length. */
	if (info->range != 0U)
		count += walk->code->words[pc + info->range + 1U];

	return count;
}

/* The rule ARG: each argument is the value of the register its instruction reads there. */
static void
ir_walk_uses(
	struct ir_walk *walk,
	uint32_t block,
	uint32_t pc,
	uint32_t node)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	uint32_t count;
	uint32_t index;
	uint32_t reg;

	/* As many arguments as reads. */
	graph = walk->graph;
	made = &graph->nodes[node];
	count = ir_walk_reads_count(walk, pc);
	if (made->arg_count != count) {
		ir_walk_violation(walk, VM_JIT_IR_RULE_ARG, block, node, pc);
		return;
	}

	/* Each one its register's value; a dead register is LIVE's to count. */
	for (index = 0; index < count; index++) {
		reg = ir_walk_reads(walk, pc, index);
		if (walk->registers[reg] != IR_WALK_DEAD && walk->values[graph->args[made->args + index]] != walk->registers[reg])
			ir_walk_violation(walk, VM_JIT_IR_RULE_ARG, block, node, pc);
	}
}

/* The rule FRAME: each register of a node's state holds the value the state says. */
static void
ir_walk_state(
	struct ir_walk *walk,
	uint32_t block,
	uint32_t node)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	const struct vm_jit_ir_state *state;
	const struct vm_jit_ir_entry *entry;
	uint32_t index;

	/* A node with no state cannot leave. */
	graph = walk->graph;
	made = &graph->nodes[node];
	if (made->state == VM_JIT_IR_NONE)
		return;

	/* Each register of the state. */
	state = &graph->states[made->state];
	for (index = 0; index < state->count; index++) {
		entry = &graph->entries[state->first + index];
		if (entry->reg >= walk->code->register_count || walk->registers[entry->reg] != walk->values[entry->value])
			ir_walk_violation(walk, VM_JIT_IR_RULE_FRAME, block, node, made->pc);
	}
}

/* The rule FRAME for the values kept at a block's end, which a later pass reads as it does a state. */
static void
ir_walk_outs(
	struct ir_walk *walk,
	uint32_t block)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *made;
	const struct vm_jit_ir_entry *entry;
	uint32_t index;

	/* Each register the end keeps. */
	graph = walk->graph;
	made = &graph->blocks[block];
	for (index = 0; index < made->out_count; index++) {
		entry = &graph->entries[made->outs + index];
		if (entry->reg >= walk->code->register_count || walk->registers[entry->reg] != walk->values[entry->value])
			ir_walk_violation(walk, VM_JIT_IR_RULE_FRAME, block, entry->value, made->pc);
	}
}

/* Takes the registers that are not alive for dead. */
static void
ir_walk_kill(
	struct ir_walk *walk,
	const uint32_t *alive)
{
	uint32_t reg;
	uint32_t held;

	/* Every register not in the set. */
	for (reg = 0; reg < walk->code->register_count; reg++) {
		held = alive[reg / IR_WALK_BITS] & (1U << (reg % IR_WALK_BITS));
		if (held == 0U)
			walk->registers[reg] = IR_WALK_DEAD;
	}
}

/* The rule LIST: the next node is the instruction's. */
static int
ir_walk_listed(
	struct ir_walk *walk,
	uint32_t block,
	uint32_t node,
	uint32_t op,
	uint32_t pc,
	uint32_t opcode)
{
	const struct vm_jit_ir_node *made;

	/* The node there is of this instruction. */
	if (node != VM_JIT_IR_NONE) {
		made = &walk->graph->nodes[node];
		if (made->op == op && made->pc == pc && made->opcode == opcode)
			return 1;
	}

	/* Else it is missing. */
	ir_walk_violation(walk, VM_JIT_IR_RULE_LIST, block, node, pc);

	return 0;
}

/* Gives the mark of one of an instruction's results as it is passed now. */
static uint64_t
ir_walk_result(
	const struct ir_walk *walk,
	uint32_t pc,
	uint32_t result)
{
	return IR_WALK_RESULT | (uint64_t)pc << IR_WALK_PC_SHIFT | (uint64_t)walk->passes[pc] << IR_WALK_PASS_SHIFT |
	       result;
}

/* Gives the mark of a value that its kind and what comes with it say whole. */
static uint64_t
ir_walk_value(
	uint32_t op,
	uint32_t aux)
{
	/* The empty value has nothing more. */
	if (op == VM_JIT_IR_EMPTY)
		return IR_WALK_EMPTY;

	/* An integer, else a constant of the pool. */
	if (op == VM_JIT_IR_INT)
		return IR_WALK_INT | aux;

	return IR_WALK_POOL | aux;
}

/* Counts a violation of a walk's rule. */
static void
ir_walk_violation(
	struct ir_walk *walk,
	uint32_t rule,
	uint32_t block,
	uint32_t node,
	uint32_t pc)
{
	vm_jit_ir_report_add(walk->report, rule, block, node, pc);
}
