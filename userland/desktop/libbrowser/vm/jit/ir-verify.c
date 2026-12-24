/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the intermediate code's structure.
 *
 * vm_jit_ir_verify counts, rule by rule, what is wrong with a graph: its ids
 * and lists, its edges, the order of its blocks' nodes, the kinds of the
 * values its nodes hold and take, the dominance of the definitions over their uses,
 * the states of the nodes that may leave the compiled code, that no exit comes
 * after an instruction's effect, the number of each node's arguments, that
 * every check of a boxed value is there unless the typing of the phis made it
 * needless, and that a typed value used past its block is kept at the end of
 * the blocks on the way.  vm_jit_flow_verify counts the sets of a flow that are not the
 * fixed point of the liveness.
 *
 * Nothing here takes what the maker of the graph or of the flow computed on
 * trust where it can be worked out again: the dominators are found with sets
 * and not by the maker's method, the arguments' numbers are counted from the
 * opcodes' table and the words, and the flow's sets are propagated again
 * instruction by instruction.  A graph is never changed.
 *
 * A graph whose ids or edges are wrong is not looked at further, for every
 * other check follows them.
 */

#include "vm/jit/ir.h"
#include "vm/jit/typed.h"
#include "vm/bytecode.h"

#include <errno.h>
#include <string.h>

/* The registers of one word of a set. */
#define IR_VERIFY_BITS		32U

/* The marks of a node that may leave the compiled code. */
#define IR_VERIFY_LEAVES	(VM_JIT_IR_THROW | VM_JIT_IR_STOP | VM_JIT_IR_COLLECT | VM_JIT_IR_SCRIPT | \
				 VM_JIT_IR_FRAME | VM_JIT_IR_EXIT)

/* What one check of a graph works with. */
struct ir_verify {
	const struct vm_jit_ir *graph;
	struct vm_jit_ir_report *report;
	struct wb_arena arena;
	uint32_t *position;	/* by node: its place in its block's list */
	uint8_t *visited;	/* by node: whether a list has reached it */
	uint32_t *dom;		/* by block: the blocks that dominate it, one set of dom_words each */
	uint32_t *sizes;	/* by block: how many blocks dominate it */
	uint32_t dom_words;
	uint32_t *kept_in;	/* by node: one more than the block whose predecessors were last counted for it */
	uint32_t *kept;		/* by node: how many of them, in their order, end with it */
	uint32_t *rows;		/* the registers alive before each instruction of the flow block rows_of */
	uint32_t rows_of;
};

static int ir_verify_room(struct ir_verify *verify);
static void ir_verify_ids(struct ir_verify *verify);
static void ir_verify_block_ids(struct ir_verify *verify, uint32_t id);
static void ir_verify_node_ids(struct ir_verify *verify, uint32_t block, uint32_t node);
static int ir_verify_instruction_ids(const struct vm_jit_ir *graph, const struct vm_jit_ir_node *node);
static int ir_verify_value_id(const struct vm_jit_ir *graph, uint32_t value);
static int ir_verify_entry_ids(const struct vm_jit_ir *graph, uint32_t first, uint32_t count);
static void ir_verify_edges(struct ir_verify *verify);
static uint32_t ir_verify_times(const uint32_t *list, uint32_t count, uint32_t item);
static void ir_verify_blocks(struct ir_verify *verify);
static void ir_verify_block_order(struct ir_verify *verify, uint32_t id);
static uint32_t ir_verify_successors(uint32_t op);
static int ir_verify_ends(uint32_t op);
static void ir_verify_values(struct ir_verify *verify);
static void ir_verify_node_values(struct ir_verify *verify, uint32_t block, uint32_t node);
static const struct vm_jit_typed *ir_verify_typed(uint32_t op);
static int ir_verify_held(uint32_t repr);
static int ir_verify_own_repr(const struct vm_jit_ir_node *node);
static int ir_verify_argument_repr(const struct vm_jit_ir_node *made, uint32_t index, uint32_t repr);
static int ir_verify_projection(const struct vm_jit_ir *graph, uint32_t block, uint32_t node);
static void ir_verify_entry_values(struct ir_verify *verify, uint32_t first, uint32_t count, uint32_t block,
				   uint32_t node, uint32_t pc);
static int ir_verify_dominators(struct ir_verify *verify);
static void ir_verify_dominator_tree(struct ir_verify *verify);
static void ir_verify_dominance(struct ir_verify *verify);
static void ir_verify_node_dominance(struct ir_verify *verify, uint32_t block, uint32_t node);
static int ir_verify_defined_before(const struct ir_verify *verify, uint32_t value, uint32_t block, uint32_t position);
static int ir_verify_defined_by(const struct ir_verify *verify, uint32_t value, uint32_t block);
static void ir_verify_outs(struct ir_verify *verify, uint32_t id);
static const uint32_t *ir_verify_outs_set(const struct vm_jit_ir *graph, uint32_t id);
static void ir_verify_states(struct ir_verify *verify);
static void ir_verify_state(struct ir_verify *verify, uint32_t block, uint32_t node);
static const uint32_t *ir_verify_before(struct ir_verify *verify, uint32_t flow_block, uint32_t pc);
static int ir_verify_set_matches(const struct vm_jit_ir *graph, uint32_t first, uint32_t count, const uint32_t *set);
static void ir_verify_arity(struct ir_verify *verify);
static void ir_verify_order(struct ir_verify *verify);
static void ir_verify_checks(struct ir_verify *verify);
static void ir_verify_kept(struct ir_verify *verify);
static void ir_verify_kept_count(struct ir_verify *verify, uint32_t block);
static void ir_verify_kept_value(struct ir_verify *verify, uint32_t block, uint32_t value, uint32_t node, uint32_t pc);
static void ir_verify_kept_argument(struct ir_verify *verify, uint32_t block, uint32_t node, uint32_t index);
static int ir_verify_typed_value(const struct vm_jit_ir *graph, uint32_t value);
static int ir_verify_entry_of_graph(const struct vm_jit_ir *graph);
static int ir_verify_block_place(const struct vm_jit_ir *graph, uint32_t id);
static int ir_verify_aux(const struct vm_jit_ir *graph, const struct vm_jit_ir_node *node);
static void ir_verify_flow_block(const struct vm_jit_flow *flow, uint32_t index, uint32_t *sets, uint32_t *pcs,
				 uint32_t *rows, struct vm_jit_ir_report *report);
static void ir_verify_flow_out(const struct vm_jit_flow *flow, uint32_t index, uint32_t *out);
static uint32_t ir_verify_pcs(const struct vm_jit_flow *flow, const struct vm_jit_flow_block *block, uint32_t *pcs);
static void ir_verify_step_back(const struct vm_jit_flow *flow, const struct vm_jit_flow_block *block, uint32_t pc,
				uint32_t *set);

/*
 * Counts one violation of a rule, keeping the first one's place.  The rule is
 * one of enum vm_jit_ir_rule.
 */
void
vm_jit_ir_report_add(
	struct vm_jit_ir_report *report,
	uint32_t rule,
	uint32_t block,
	uint32_t node,
	uint32_t pc)
{
	if (report->total == 0U) {
		report->rule = rule;
		report->block = block;
		report->node = node;
		report->pc = pc;
	}

	report->counts[rule]++;
	report->total++;
}

/*
 * Counts the registers the instruction at pc reads: the operands the opcodes'
 * table names, then the range's count.  The walk counts them with this too;
 * the builder counts its own.
 */
uint32_t
vm_jit_ir_reads_count(
	const struct vm_code *code,
	uint32_t pc)
{
	const struct vm_jit_ir_opcode *info;
	uint32_t count;
	uint32_t bits;

	/* One for each operand read. */
	info = &vm_jit_ir_opcodes[code->words[pc]];
	count = 0;
	for (bits = info->reads; bits != 0U; bits >>= 1) {
		if ((bits & 1U) != 0U)
			count++;
	}

	/* And the range's length. */
	if (info->range != 0U)
		count += code->words[pc + info->range + 1U];

	/* Succeeded: the registers read are counted. */
	return count;
}

/*
 * Checks a graph's structure, adding what is wrong to the report, which the
 * caller has zeroed.  Returns 0, or ENOMEM.
 */
int
vm_jit_ir_verify(
	const struct vm_jit_ir *graph,
	struct vm_jit_ir_report *report)
{
	struct ir_verify verify;
	uint32_t before;
	int error;

	memset(&verify, 0, sizeof(verify));
	verify.graph = graph;
	verify.report = report;
	verify.rows_of = VM_JIT_IR_NONE;
	wb_arena_init(&verify.arena, 0);

	/* The ids and lists, then the edges: everything after follows them. */
	before = report->total;
	error = ir_verify_room(&verify);
	if (error == 0) {
		ir_verify_ids(&verify);
		if (report->total == before)
			ir_verify_edges(&verify);
	}

	/* The rest: the blocks' order, the values, the dominators, the states, the arguments and the exits. */
	if (error == 0 && report->total == before) {
		ir_verify_blocks(&verify);
		ir_verify_values(&verify);
		error = ir_verify_dominators(&verify);
		if (error == 0) {
			ir_verify_dominator_tree(&verify);
			ir_verify_dominance(&verify);
			ir_verify_states(&verify);
			ir_verify_arity(&verify);
			ir_verify_order(&verify);
			ir_verify_checks(&verify);
			ir_verify_kept(&verify);
		}
	}

	wb_arena_release(&verify.arena);
	if (error != 0)
		return error;

	/* Succeeded: the graph is checked. */
	return 0;
}

/*
 * Checks that a flow's sets are the fixed point of the liveness, block by
 * block, adding what is not to the report, which the caller has zeroed.
 * Returns 0, or ENOMEM.
 */
int
vm_jit_flow_verify(
	const struct vm_jit_flow *flow,
	struct vm_jit_ir_report *report)
{
	struct wb_arena arena;
	uint32_t *sets;
	uint32_t *pcs;
	uint32_t *rows;
	uint32_t index;

	/* Room for three sets, a block's instructions and the sets before them. */
	wb_arena_init(&arena, 0);
	sets = wb_arena_alloc(&arena, 3U * (size_t)flow->words * sizeof(*sets));
	if (sets == NULL) {
		wb_arena_release(&arena);
		return ENOMEM;
	}

	/* The offsets of a block's instructions. */
	pcs = wb_arena_alloc(&arena, ((size_t)flow->insns_most + 1U) * sizeof(*pcs));
	if (pcs == NULL) {
		wb_arena_release(&arena);
		return ENOMEM;
	}

	/* The sets before them. */
	rows = wb_arena_alloc(&arena, ((size_t)flow->insns_most * flow->words + 1U) * sizeof(*rows));
	if (rows == NULL) {
		wb_arena_release(&arena);
		return ENOMEM;
	}

	/* Each block that is reached. */
	for (index = 0; index < flow->block_count; index++) {
		if (flow->blocks[index].number != VM_JIT_IR_NONE)
			ir_verify_flow_block(flow, index, sets, pcs, rows, report);
	}

	wb_arena_release(&arena);

	/* Succeeded: the flow is checked. */
	return 0;
}

/* Takes the room the checks of the nodes and states need. */
static int
ir_verify_room(
	struct ir_verify *verify)
{
	const struct vm_jit_ir *graph;
	size_t nodes;
	size_t rows;

	graph = verify->graph;
	nodes = (size_t)graph->node_count + 1U;
	rows = (size_t)graph->flow->insns_most * graph->flow->words + 1U;

	/* The nodes' places in their lists. */
	verify->position = wb_arena_alloc(&verify->arena, nodes * sizeof(*verify->position));
	if (verify->position == NULL)
		return ENOMEM;

	/* The nodes a list has reached, none yet. */
	verify->visited = wb_arena_alloc(&verify->arena, nodes);
	if (verify->visited == NULL)
		return ENOMEM;
	memset(verify->visited, 0, nodes);

	/* The sets before a block's instructions. */
	verify->rows = wb_arena_alloc(&verify->arena, rows * sizeof(*verify->rows));
	if (verify->rows == NULL)
		return ENOMEM;

	/* The counts of the predecessors that end with a node's value, none counted yet. */
	verify->kept_in = wb_arena_alloc(&verify->arena, nodes * sizeof(*verify->kept_in));
	if (verify->kept_in == NULL)
		return ENOMEM;
	memset(verify->kept_in, 0, nodes * sizeof(*verify->kept_in));
	verify->kept = wb_arena_alloc(&verify->arena, nodes * sizeof(*verify->kept));
	if (verify->kept == NULL)
		return ENOMEM;

	/* Succeeded: the room is taken. */
	return 0;
}

/* The rule ID: every id in range, the lists whole, and no node taken out still used. */
static void
ir_verify_ids(
	struct ir_verify *verify)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *node;
	uint32_t id;
	int good;

	graph = verify->graph;
	if (graph->block_count == 0U) {
		vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_ID, VM_JIT_IR_NONE, VM_JIT_IR_NONE, VM_JIT_IR_NONE);
		return;
	}

	/* How and where the graph is entered. */
	good = ir_verify_entry_of_graph(graph);
	if (!good)
		vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_ID, VM_JIT_IR_NONE, VM_JIT_IR_NONE, graph->entry_pc);

	/* Each block, and the nodes its list reaches. */
	for (id = 0; id < graph->block_count; id++)
		ir_verify_block_ids(verify, id);

	/* A node in no list is one taken out. */
	for (id = 0; id < graph->node_count; id++) {
		node = &graph->nodes[id];
		if (verify->visited[id] != 0U)
			continue;
		if (node->block != VM_JIT_IR_NONE || node->op != VM_JIT_IR_NOTHING)
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_ID, node->block, id, node->pc);
	}
}

/* Checks a block's ids and walks its list, checking each node on it. */
static void
ir_verify_block_ids(
	struct ir_verify *verify,
	uint32_t id)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *block;
	uint32_t node;
	uint32_t previous;
	uint32_t index;
	uint32_t place;
	int outs;
	int placed;
	int good;

	graph = verify->graph;
	block = &graph->blocks[id];

	/* Its edges out. */
	good = 1;
	if (block->succ_count > 2U)
		good = 0;

	/* Each leads to a block of the graph. */
	for (index = 0; good && index < block->succ_count; index++) {
		if (block->succ[index] >= graph->block_count)
			good = 0;
	}

	/* Its edges in. */
	if ((uint64_t)block->preds + block->pred_count > graph->pred_count)
		good = 0;

	/* Each comes from a block of the graph. */
	for (index = 0; good && index < block->pred_count; index++) {
		if (graph->preds[block->preds + index] >= graph->block_count)
			good = 0;
	}

	/* Its dominator. */
	if (block->idom != VM_JIT_IR_NONE && block->idom >= graph->block_count)
		good = 0;

	/* The values its end keeps. */
	outs = ir_verify_entry_ids(graph, block->outs, block->out_count);
	if (!outs)
		good = 0;

	/* Its flow block, none for the entry. */
	if (id == 0U && block->flow != VM_JIT_IR_NONE)
		good = 0;
	else if (id != 0U && block->flow >= graph->flow->block_count)
		good = 0;

	/* Its kind, and the offset that kind has. */
	placed = ir_verify_block_place(graph, id);
	if (!placed)
		good = 0;
	if (!good)
		vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_ID, id, VM_JIT_IR_NONE, block->pc);

	/* Its list, which cannot be longer than the nodes are many. */
	previous = VM_JIT_IR_NONE;
	node = block->first;
	for (place = 0;
	     node != VM_JIT_IR_NONE;
	     place++) {
		if (node >= graph->node_count || verify->visited[node] != 0U) {
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_ID, id, node, block->pc);
			return;
		}

		verify->visited[node] = 1;
		verify->position[node] = place;
		if (graph->nodes[node].block != id || graph->nodes[node].prev != previous)
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_ID, id, node, graph->nodes[node].pc);
		ir_verify_node_ids(verify, id, node);
		previous = node;
		node = graph->nodes[node].next;
	}

	if (block->last != previous)
		vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_ID, id, block->last, block->pc);
}

/* Checks a listed node's operation, instruction, arguments and state. */
static void
ir_verify_node_ids(
	struct ir_verify *verify,
	uint32_t block,
	uint32_t node)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	const struct vm_jit_ir_state *state;
	uint32_t index;
	int instruction;
	int numbered;
	int good;

	graph = verify->graph;
	made = &graph->nodes[node];

	/* Its operation; a box is never a node, since the frame's writes box their values. */
	good = 1;
	if (made->op == VM_JIT_IR_NOTHING || made->op >= VM_JIT_IR_OP_COUNT)
		good = 0;
	if (made->op >= VM_JIT_IR_BOX_INT32 && made->op <= VM_JIT_IR_BOX_DOUBLE)
		good = 0;

	/* Its instruction. */
	instruction = ir_verify_instruction_ids(graph, made);
	if (!instruction)
		good = 0;

	/* The register or constant it names. */
	numbered = ir_verify_aux(graph, made);
	if (!numbered)
		good = 0;

	/* Its arguments are nodes not taken out. */
	if ((uint64_t)made->args + made->arg_count > graph->arg_count)
		good = 0;

	/* Argument by argument. */
	for (index = 0; good && index < made->arg_count; index++)
		good = ir_verify_value_id(graph, graph->args[made->args + index]);

	/* So are its state's values. */
	if (good && made->state != VM_JIT_IR_NONE) {
		if (made->state >= graph->state_count) {
			good = 0;
		} else {
			state = &graph->states[made->state];
			good = ir_verify_entry_ids(graph, state->first, state->count);
		}
	}

	if (!good)
		vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_ID, block, node, made->pc);
}

/* Tells whether a graph is entered by a call at its first instruction or by a loop at a block's head. */
static int
ir_verify_entry_of_graph(
	const struct vm_jit_ir *graph)
{
	const struct vm_code *code;

	/* One of the two ways in. */
	if (graph->entry_kind != VM_JIT_IR_ENTRY_CALL && graph->entry_kind != VM_JIT_IR_ENTRY_LOOP)
		return 0;

	/* At a block's head; a call enters at the first instruction. */
	code = graph->flow->code;
	if (graph->entry_pc >= code->word_count)
		return 0;
	if (graph->flow->block_of[graph->entry_pc] == VM_JIT_IR_NONE)
		return 0;
	if (graph->entry_kind == VM_JIT_IR_ENTRY_CALL && graph->entry_pc != 0U)
		return 0;

	/* Succeeded: the graph is entered as one can be. */
	return 1;
}

/*
 * Tells whether a block is of a kind there is and at that kind's offset: the
 * entry's, the start of its flow block, or the step its edge leaves.
 */
static int
ir_verify_block_place(
	const struct vm_jit_ir *graph,
	uint32_t id)
{
	const struct vm_jit_ir_block *block;
	const struct vm_jit_flow_block *bytes;

	block = &graph->blocks[id];
	if (block->kind == VM_JIT_IR_BLOCK_ENTRY) {
		if (block->pc != graph->entry_pc)
			return 0;

		/* The entry is at the entry's offset. */
		return 1;
	}

	/* No other kind is known. */
	if (block->kind != VM_JIT_IR_BLOCK_BODY && block->kind != VM_JIT_IR_BLOCK_EDGE)
		return 0;

	/* The other two kinds are of a block of the flow. */
	if (block->flow >= graph->flow->block_count)
		return 0;

	/* A body starts where its flow block starts. */
	bytes = &graph->flow->blocks[block->flow];
	if (block->kind == VM_JIT_IR_BLOCK_BODY) {
		if (block->pc != bytes->start)
			return 0;

		/* The body is there. */
		return 1;
	}

	/* An edge leaves the step, its flow block's last instruction. */
	if (block->pc != bytes->last)
		return 0;

	/* Succeeded: the edge's block is at its step. */
	return 1;
}

/* Tells whether the register or constant a node's aux names is one the unit has. */
static int
ir_verify_aux(
	const struct vm_jit_ir *graph,
	const struct vm_jit_ir_node *node)
{
	const struct vm_code *code;

	/* An entry and a phi name a register. */
	code = graph->flow->code;
	if (node->op == VM_JIT_IR_ENTRY || node->op == VM_JIT_IR_PHI) {
		if (node->aux >= code->register_count)
			return 0;

		/* One the frame has. */
		return 1;
	}

	/* A pool value names a constant. */
	if (node->op == VM_JIT_IR_POOL && node->aux >= code->constant_count)
		return 0;

	/* Succeeded: what it names, if anything, is there. */
	return 1;
}

/* Tells whether an instruction's node names an instruction of the unit. */
static int
ir_verify_instruction_ids(
	const struct vm_jit_ir *graph,
	const struct vm_jit_ir_node *node)
{
	const struct vm_code *code;
	uint32_t width;

	/* The other nodes name no instruction. */
	if (node->op < VM_JIT_IR_GENERIC ||
	    node->op == VM_JIT_IR_JUMP ||
	    node->op == VM_JIT_IR_EXITS)
		return 1;

	/* Its opcode, at its offset, whole within the unit. */
	code = graph->flow->code;
	if (node->opcode >= VM_OPCODE_COUNT || node->pc >= code->word_count)
		return 0;
	if (code->words[node->pc] != node->opcode)
		return 0;
	width = 1U + vm_opcodes[node->opcode].operand_count;
	if (width > code->word_count - node->pc)
		return 0;

	/* Succeeded: the instruction is whole. */
	return 1;
}

/* Tells whether a value names a node that is not taken out. */
static int
ir_verify_value_id(
	const struct vm_jit_ir *graph,
	uint32_t value)
{
	/* In range, and in a block. */
	if (value >= graph->node_count)
		return 0;
	if (graph->nodes[value].block == VM_JIT_IR_NONE)
		return 0;

	/* Succeeded: it is a node in a block. */
	return 1;
}

/* Tells whether a list of entries is in range and names nodes that are not taken out. */
static int
ir_verify_entry_ids(
	const struct vm_jit_ir *graph,
	uint32_t first,
	uint32_t count)
{
	uint32_t index;
	int good;

	/* The list, then each of its values. */
	good = 1;
	if ((uint64_t)first + count > graph->entry_count)
		good = 0;

	/* Value by value. */
	for (index = 0; good && index < count; index++)
		good = ir_verify_value_id(graph, graph->entries[first + index].value);

	/* Gives whether every one is. */
	return good;
}

/* The rule EDGE: successors and predecessors agree, the entry's place and the loops' marks. */
static void
ir_verify_edges(
	struct ir_verify *verify)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *block;
	const struct vm_jit_ir_block *other;
	uint32_t id;
	uint32_t edge;
	uint32_t end;
	uint32_t into;
	uint32_t out;
	int back;
	int marked;
	int good;

	/* Every block's edges out and in. */
	graph = verify->graph;
	for (id = 0; id < graph->block_count; id++) {
		block = &graph->blocks[id];
		good = 1;

		/* Each edge out is among the other end's edges in as often. */
		for (edge = 0; edge < block->succ_count; edge++) {
			end = block->succ[edge];
			other = &graph->blocks[end];
			into = ir_verify_times(&graph->preds[other->preds], other->pred_count, id);
			out = ir_verify_times(block->succ, block->succ_count, end);
			if (into != out)
				good = 0;
		}

		/* And each edge in among the other end's edges out. */
		back = 0;
		for (edge = 0; edge < block->pred_count; edge++) {
			end = graph->preds[block->preds + edge];
			other = &graph->blocks[end];
			into = ir_verify_times(&graph->preds[block->preds], block->pred_count, end);
			out = ir_verify_times(other->succ, other->succ_count, id);
			if (into != out)
				good = 0;
			if (end >= id)
				back = 1;
		}

		/* The first block alone is the entry and has no edge in; an edge's block has one in and one out. */
		if (id == 0U &&
		    (block->kind != VM_JIT_IR_BLOCK_ENTRY ||
		     block->pred_count != 0U))
			good = 0;
		else if (id != 0U &&
			 (block->kind == VM_JIT_IR_BLOCK_ENTRY ||
			  block->pred_count == 0U))
			good = 0;
		if (block->kind == VM_JIT_IR_BLOCK_EDGE &&
		    (block->pred_count != 1U ||
		     block->succ_count != 1U))
			good = 0;

		/* A loop's mark stands where an edge comes back. */
		marked = 0;
		if ((block->flags & VM_JIT_IR_BLOCK_LOOP) != 0U)
			marked = 1;
		if (marked != back)
			good = 0;
		if (!good)
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_EDGE, id, VM_JIT_IR_NONE, block->pc);
	}
}

/* Counts how often an item is in a list. */
static uint32_t
ir_verify_times(
	const uint32_t *list,
	uint32_t count,
	uint32_t item)
{
	uint32_t index;
	uint32_t times;

	/* One for each place the item stands. */
	times = 0;
	for (index = 0; index < count; index++) {
		if (list[index] == item)
			times++;
	}

	/* Gives how often. */
	return times;
}

/* The rule BLOCK for every block. */
static void
ir_verify_blocks(
	struct ir_verify *verify)
{
	uint32_t id;

	/* Block by block. */
	for (id = 0; id < verify->graph->block_count; id++)
		ir_verify_block_order(verify, id);
}

/*
 * The rule BLOCK: the phis first, with an argument for each edge in; the last
 * node, and only it, ends the block; and the edges out are those the ending
 * node has.
 */
static void
ir_verify_block_order(
	struct ir_verify *verify,
	uint32_t id)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *block;
	const struct vm_jit_ir_node *node;
	uint32_t at;
	uint32_t successors;
	int ends;
	int body;

	graph = verify->graph;
	block = &graph->blocks[id];
	if (block->last == VM_JIT_IR_NONE) {
		vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_BLOCK, id, VM_JIT_IR_NONE, block->pc);
		return;
	}

	/* Each node in turn: the phis before the others, and no ending node but the last. */
	body = 0;
	for (at = block->first; at != VM_JIT_IR_NONE; at = graph->nodes[at].next) {
		node = &graph->nodes[at];
		if (node->op == VM_JIT_IR_PHI) {
			if (body != 0 || node->arg_count != block->pred_count)
				vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_BLOCK, id, at, node->pc);
		} else {
			body = 1;
		}

		ends = ir_verify_ends(node->op);
		if ((ends != 0) != (at == block->last))
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_BLOCK, id, at, node->pc);
	}

	/* The edges out that the ending node has. */
	node = &graph->nodes[block->last];
	successors = ir_verify_successors(node->op);
	ends = ir_verify_ends(node->op);
	if (ends != 0 && block->succ_count != successors)
		vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_BLOCK, id, block->last, node->pc);
}

/* Gives how many edges out an ending node has. */
static uint32_t
ir_verify_successors(
	uint32_t op)
{
	if (op == VM_JIT_IR_JUMP)
		return 1;
	if (op == VM_JIT_IR_BRANCH || op == VM_JIT_IR_NEXT)
		return 2;

	/* The others lead nowhere. */
	return 0;
}

/* Tells whether a node of an operation ends its block. */
static int
ir_verify_ends(
	uint32_t op)
{
	/* The ending operations stand together. */
	if (op < VM_JIT_IR_JUMP || op > VM_JIT_IR_EXITS)
		return 0;

	/* It is one of them. */
	return 1;
}

/* The rule REPR for every node's arguments, every state and every block's end. */
static void
ir_verify_values(
	struct ir_verify *verify)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *block;
	uint32_t id;
	uint32_t node;

	/* Each block's nodes, then the values its end keeps. */
	graph = verify->graph;
	for (id = 0; id < graph->block_count; id++) {
		block = &graph->blocks[id];

		/* Node by node. */
		for (node = block->first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next)
			ir_verify_node_values(verify, id, node);
		ir_verify_entry_values(verify, block->outs, block->out_count, id, VM_JIT_IR_NONE, block->pc);
	}
}

/*
 * The rule REPR for one node: its own value is of a kind its operation can
 * hold, a PROJ is of one of its two shapes, and each of its arguments is of a
 * kind its place takes; only the result of a for-in or for-of step is taken
 * from the step's node, which has none.
 */
static void
ir_verify_node_values(
	struct ir_verify *verify,
	uint32_t block,
	uint32_t node)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	const struct vm_jit_ir_node *argument;
	const struct vm_jit_ir_state *state;
	uint32_t index;
	int shaped;
	int good;

	/* What the node holds itself. */
	graph = verify->graph;
	made = &graph->nodes[node];
	good = ir_verify_own_repr(made);
	if (!good)
		vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_REPR, block, node, made->pc);

	/* A PROJ takes a second result or a step's next value. */
	if (made->op == VM_JIT_IR_PROJ) {
		shaped = ir_verify_projection(graph, block, node);
		if (!shaped)
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_REPR, block, node, made->pc);
	}

	/* What its arguments hold. */
	for (index = 0; index < made->arg_count; index++) {
		argument = &graph->nodes[graph->args[made->args + index]];
		if (made->op == VM_JIT_IR_PROJ &&
		    made->aux == 0U &&
		    argument->op == VM_JIT_IR_NEXT)
			continue;
		good = ir_verify_argument_repr(made, index, argument->repr);
		if (!good)
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_REPR, block, node, made->pc);
	}

	/* Its state's values. */
	if (made->state != VM_JIT_IR_NONE) {
		state = &graph->states[made->state];
		ir_verify_entry_values(verify, state->first, state->count, block, node, made->pc);
	}
}

/* Gives the row of a typed operation's node, or NULL for every other node. */
static const struct vm_jit_typed *
ir_verify_typed(
	uint32_t op)
{
	/* The one place that asks what is typed. */
	return vm_jit_typed_op(op);
}

/* Tells whether a kind is one a value of a graph's upper level is held as. */
static int
ir_verify_held(
	uint32_t repr)
{
	if (repr == VM_JIT_REPR_BOXED ||
	    repr == VM_JIT_REPR_INT32 ||
	    repr == VM_JIT_REPR_DOUBLE ||
	    repr == VM_JIT_REPR_BOOL)
		return 1;

	/* No value, or the inside of the heap. */
	return 0;
}

/*
 * Tells whether a node holds its value as its operation can: a typed operation
 * as its row says, a phi boxed or as the kind it was typed to, an int32
 * constant boxed or as an int32, every other value boxed, and a node with no
 * value as none.
 */
static int
ir_verify_own_repr(
	const struct vm_jit_ir_node *node)
{
	const struct vm_jit_typed *typed;
	uint32_t wanted;
	int held;

	/* A typed operation's row says. */
	typed = ir_verify_typed(node->op);
	if (typed != NULL) {
		if (node->repr != typed->gives)
			return 0;

		/* As it gives. */
		return 1;
	}

	/* A phi is held as any kind, a constant int32 as itself too. */
	if (node->op == VM_JIT_IR_PHI) {
		held = ir_verify_held(node->repr);
		if (!held)
			return 0;

		/* A kind a phi holds. */
		return 1;
	}
	if (node->op == VM_JIT_IR_INT && node->repr == VM_JIT_REPR_INT32)
		return 1;

	/* The values the frame, the unit and the other nodes give, then an instruction's result. */
	wanted = VM_JIT_REPR_NONE;
	if (node->op >= VM_JIT_IR_ENTRY && node->op <= VM_JIT_IR_PROJ)
		wanted = VM_JIT_REPR_BOXED;

	/* An instruction with a result, but a step, whose result its edge's PROJ has. */
	if (node->op >= VM_JIT_IR_GENERIC && node->op <= VM_JIT_IR_LOOP) {
		if (vm_jit_ir_opcodes[node->opcode].result != 0U)
			wanted = VM_JIT_REPR_BOXED;
	}
	if (node->repr != wanted)
		return 0;

	/* Held as it should be. */
	return 1;
}

/*
 * Tells whether a node's argument of a kind is one its place takes.  A typed
 * operation takes exactly what its row names.  A typed phi takes its own kind,
 * or an int32 into a double.  A conditional jump takes a boxed value or a
 * truth.  A boxed phi and an instruction take any kind, since what they keep
 * is boxed when it is written to the frame.  Every other node takes a boxed
 * value.
 */
static int
ir_verify_argument_repr(
	const struct vm_jit_ir_node *made,
	uint32_t index,
	uint32_t repr)
{
	const struct vm_jit_typed *typed;
	int held;

	/* A typed operation's operands; an argument more than it takes is ARITY's to count. */
	typed = ir_verify_typed(made->op);
	if (typed != NULL) {
		if (index < typed->operands && repr != typed->takes[index])
			return 0;

		/* The kind the operand has. */
		return 1;
	}

	/* A typed phi's edges. */
	if (made->op == VM_JIT_IR_PHI && made->repr != VM_JIT_REPR_BOXED) {
		if (repr == made->repr)
			return 1;
		if (made->repr == VM_JIT_REPR_DOUBLE && repr == VM_JIT_REPR_INT32)
			return 1;

		/* Another kind. */
		return 0;
	}

	/* A conditional jump. */
	if (made->op == VM_JIT_IR_BRANCH) {
		if (repr == VM_JIT_REPR_BOXED || repr == VM_JIT_REPR_BOOL)
			return 1;

		/* A number has no truth of its own here. */
		return 0;
	}

	/* A boxed phi and the instructions. */
	if (made->op == VM_JIT_IR_PHI ||
	    (made->op >= VM_JIT_IR_GENERIC &&
	     made->op <= VM_JIT_IR_LEAVE)) {
		held = ir_verify_held(repr);
		if (!held)
			return 0;

		/* A kind the frame's write can box. */
		return 1;
	}

	/* The rest take what is boxed. */
	if (repr != VM_JIT_REPR_BOXED)
		return 0;

	/* It is. */
	return 1;
}

/*
 * Tells whether a PROJ is of one of its shapes: the second result of the
 * instruction of the node just before it, or, on a for-in or for-of loop's
 * edge, the next value of the step that ends the edge's one predecessor.
 */
static int
ir_verify_projection(
	const struct vm_jit_ir *graph,
	uint32_t block,
	uint32_t node)
{
	const struct vm_jit_ir_block *owner;
	const struct vm_jit_ir_block *from;
	const struct vm_jit_ir_node *made;
	const struct vm_jit_ir_node *argument;
	uint32_t value;
	uint32_t pred;

	/* A wrong number of arguments is ARITY's to count. */
	made = &graph->nodes[node];
	if (made->arg_count != 1U)
		return 1;
	value = graph->args[made->args];
	argument = &graph->nodes[value];

	/* A second result: of the instruction before it, which has one; a PROJ has its opcode too but is no instruction. */
	if (made->aux == 1U) {
		if (value != made->prev || argument->opcode >= VM_OPCODE_COUNT)
			return 0;
		if (argument->op < VM_JIT_IR_GENERIC || argument->op > VM_JIT_IR_CONSTRUCT)
			return 0;
		if (vm_jit_ir_opcodes[argument->opcode].second == 0U)
			return 0;

		/* The instruction has that second result. */
		return 1;
	}

	/* Else a step's next value, on the edge after the step. */
	owner = &graph->blocks[block];
	if (made->aux != 0U ||
	    owner->kind != VM_JIT_IR_BLOCK_EDGE ||
	    owner->pred_count != 1U)
		return 0;
	pred = graph->preds[owner->preds];
	from = &graph->blocks[pred];
	if (value != from->last || argument->op != VM_JIT_IR_NEXT)
		return 0;

	/* Succeeded: it takes the step's next value. */
	return 1;
}

/* The rule REPR for a list of registers' values: each one is a value. */
static void
ir_verify_entry_values(
	struct ir_verify *verify,
	uint32_t first,
	uint32_t count,
	uint32_t block,
	uint32_t node,
	uint32_t pc)
{
	const struct vm_jit_ir *graph;
	uint32_t index;
	uint32_t value;

	/* Entry by entry. */
	graph = verify->graph;
	for (index = 0; index < count; index++) {
		value = graph->entries[first + index].value;
		if (graph->nodes[value].repr == VM_JIT_REPR_NONE)
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_REPR, block, node, pc);
	}
}

/*
 * Finds the blocks that dominate each block, with sets: the first block's is
 * itself alone, and every other block's is itself and what all the sets of
 * its edges in share, again and again until none changes.
 */
static int
ir_verify_dominators(
	struct ir_verify *verify)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *block;
	uint32_t *next;
	uint32_t *set;
	const uint32_t *from;
	uint64_t size;
	uint32_t words;
	uint32_t id;
	uint32_t edge;
	uint32_t word;
	int changed;
	int other;

	graph = verify->graph;
	words = (graph->block_count + IR_VERIFY_BITS - 1U) / IR_VERIFY_BITS;
	size = (uint64_t)graph->block_count * words * sizeof(*verify->dom);
	if (size > (size_t)-1 / 2U)
		return ENOMEM;
	verify->dom_words = words;
	verify->dom = wb_arena_alloc(&verify->arena, (size_t)size);
	if (verify->dom == NULL)
		return ENOMEM;

	/* How many blocks dominate each. */
	verify->sizes = wb_arena_alloc(&verify->arena, (size_t)graph->block_count * sizeof(*verify->sizes));
	if (verify->sizes == NULL)
		return ENOMEM;

	/* The set the next pass makes. */
	next = wb_arena_alloc(&verify->arena, (size_t)words * sizeof(*next));
	if (next == NULL)
		return ENOMEM;

	/* The first block dominates itself alone; every other set starts whole. */
	memset(verify->dom, 0xff, (size_t)size);
	memset(verify->dom, 0, (size_t)words * sizeof(*verify->dom));
	verify->dom[0] = 1U;

	/* Pass after pass until no set changes. */
	changed = 1;
	while (changed != 0) {
		changed = 0;

		/* Every block but the entry: itself and what dominates all its edges in. */
		for (id = 1; id < graph->block_count; id++) {
			block = &graph->blocks[id];
			memset(next, 0xff, (size_t)words * sizeof(*next));

			/* The blocks every edge in shares. */
			for (edge = 0; edge < block->pred_count; edge++) {
				from = &verify->dom[(size_t)graph->preds[block->preds + edge] * words];

				/* Word by word. */
				for (word = 0; word < words; word++)
					next[word] &= from[word];
			}

			next[id / IR_VERIFY_BITS] |= 1U << (id % IR_VERIFY_BITS);
			set = &verify->dom[(size_t)id * words];
			other = memcmp(set, next, (size_t)words * sizeof(*next));
			if (other != 0) {
				memcpy(set, next, (size_t)words * sizeof(*next));
				changed = 1;
			}
		}
	}

	/* Succeeded: the sets are found. */
	return 0;
}

/*
 * The rule DOMINATE for the tree: each block's dominator is the block of its
 * set, but itself, whose own set is largest, and its depth is the number of
 * the others.
 */
static void
ir_verify_dominator_tree(
	struct ir_verify *verify)
{
	const struct vm_jit_ir *graph;
	const uint32_t *set;
	uint32_t *sizes;
	uint32_t id;
	uint32_t other;
	uint32_t idom;
	int in;

	graph = verify->graph;

	/* How many blocks dominate each. */
	sizes = verify->sizes;
	for (id = 0; id < graph->block_count; id++) {
		set = &verify->dom[(size_t)id * verify->dom_words];
		sizes[id] = 0;

		/* Count the members of its set. */
		for (other = 0; other < graph->block_count; other++) {
			in = vm_jit_ir_set_has(set, other);
			if (in)
				sizes[id]++;
		}
	}

	/* The closest dominator of each, and its depth. */
	for (id = 0; id < graph->block_count; id++) {
		set = &verify->dom[(size_t)id * verify->dom_words];
		idom = VM_JIT_IR_NONE;

		/* The dominator that all the others dominate. */
		for (other = 0; other < graph->block_count; other++) {
			in = vm_jit_ir_set_has(set, other);
			if (!in || other == id)
				continue;
			if (idom == VM_JIT_IR_NONE || sizes[other] > sizes[idom])
				idom = other;
		}

		if (graph->blocks[id].idom != idom || graph->blocks[id].depth != sizes[id] - 1U)
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_DOMINATE, id, VM_JIT_IR_NONE, graph->blocks[id].pc);
	}
}

/* The rule DOMINATE for every node's uses, and the values kept at each block's end. */
static void
ir_verify_dominance(
	struct ir_verify *verify)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *block;
	uint32_t id;
	uint32_t node;

	/* Each block's nodes, then the values its end keeps. */
	graph = verify->graph;
	for (id = 0; id < graph->block_count; id++) {
		block = &graph->blocks[id];

		/* Node by node. */
		for (node = block->first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next)
			ir_verify_node_dominance(verify, id, node);
		ir_verify_outs(verify, id);
	}
}

/*
 * The rule DOMINATE for one node: a phi's argument is defined by the end of
 * the block its edge comes from, any other argument and every value of its
 * state before the node.
 */
static void
ir_verify_node_dominance(
	struct ir_verify *verify,
	uint32_t block,
	uint32_t node)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *owner;
	const struct vm_jit_ir_node *made;
	const struct vm_jit_ir_state *state;
	uint32_t index;
	uint32_t value;
	uint32_t pred;
	int good;

	graph = verify->graph;
	owner = &graph->blocks[block];
	made = &graph->nodes[node];

	/* Its arguments. */
	for (index = 0; index < made->arg_count; index++) {
		value = graph->args[made->args + index];
		if (made->op == VM_JIT_IR_PHI) {
			if (index >= owner->pred_count)
				break;
			pred = graph->preds[owner->preds + index];
			good = ir_verify_defined_by(verify, value, pred);
		} else {
			good = ir_verify_defined_before(verify, value, block, verify->position[node]);
		}

		if (!good)
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_DOMINATE, block, node, made->pc);
	}

	if (made->state == VM_JIT_IR_NONE)
		return;

	/* The values of its state. */
	state = &graph->states[made->state];
	for (index = 0; index < state->count; index++) {
		value = graph->entries[state->first + index].value;
		good = ir_verify_defined_before(verify, value, block, verify->position[node]);
		if (!good)
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_DOMINATE, block, node, made->pc);
	}
}

/* Tells whether a value is defined before a place of a block. */
static int
ir_verify_defined_before(
	const struct ir_verify *verify,
	uint32_t value,
	uint32_t block,
	uint32_t position)
{
	int good;

	/* In the block itself, earlier in its list. */
	if (verify->graph->nodes[value].block == block) {
		if (verify->position[value] >= position)
			return 0;

		/* Defined before the place. */
		return 1;
	}

	/* Else in a block that dominates it. */
	good = ir_verify_defined_by(verify, value, block);
	return good;
}

/* Tells whether a value is defined by the end of a block: in it, or in a block that dominates it. */
static int
ir_verify_defined_by(
	const struct ir_verify *verify,
	uint32_t value,
	uint32_t block)
{
	const uint32_t *set;
	uint32_t owner;
	int in;

	owner = verify->graph->nodes[value].block;
	set = &verify->dom[(size_t)block * verify->dom_words];
	in = vm_jit_ir_set_has(set, owner);
	if (!in)
		return 0;

	/* Its block is among those that dominate the one asked about. */
	return 1;
}

/*
 * The values kept at a block's end: each is defined by that end (the rule
 * DOMINATE), and the registers are exactly those alive there (STATE).
 */
static void
ir_verify_outs(
	struct ir_verify *verify,
	uint32_t id)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *block;
	const uint32_t *set;
	uint32_t index;
	uint32_t value;
	int good;

	/* Each value the end keeps. */
	graph = verify->graph;
	block = &graph->blocks[id];
	for (index = 0; index < block->out_count; index++) {
		value = graph->entries[block->outs + index].value;
		good = ir_verify_defined_by(verify, value, id);
		if (!good)
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_DOMINATE, id, value, block->pc);
	}

	/* The registers it keeps. */
	good = 0;
	set = ir_verify_outs_set(graph, id);
	if (set != NULL)
		good = ir_verify_set_matches(graph, block->outs, block->out_count, set);
	if (!good)
		vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_STATE, id, VM_JIT_IR_NONE, block->pc);
}

/*
 * Gives the registers alive at a block's end: at a body's, its flow block's;
 * on an edge, those alive where it goes on; and at the entry, those alive
 * where it leads.  NULL when the block leads nowhere it should.
 */
static const uint32_t *
ir_verify_outs_set(
	const struct vm_jit_ir *graph,
	uint32_t id)
{
	const struct vm_jit_flow *flow;
	const struct vm_jit_ir_block *block;
	uint32_t target;

	flow = graph->flow;
	block = &graph->blocks[id];
	if (block->kind == VM_JIT_IR_BLOCK_BODY)
		return &flow->live_out[(size_t)block->flow * flow->words];

	/* The block it goes on into. */
	if (block->kind == VM_JIT_IR_BLOCK_EDGE) {
		if (flow->blocks[block->flow].succ_count == 0U)
			return NULL;
		target = flow->blocks[block->flow].succ[0];
	} else {
		if (block->succ_count == 0U || block->succ[0] == 0U)
			return NULL;
		target = graph->blocks[block->succ[0]].flow;
	}

	/* The registers alive where it goes on. */
	return &flow->live_in[(size_t)target * flow->words];
}

/* The rule STATE for every node. */
static void
ir_verify_states(
	struct ir_verify *verify)
{
	const struct vm_jit_ir *graph;
	uint32_t id;
	uint32_t node;

	/* Every node of every block. */
	graph = verify->graph;
	for (id = 0; id < graph->block_count; id++) {
		/* Node by node. */
		for (node = graph->blocks[id].first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next)
			ir_verify_state(verify, id, node);
	}
}

/*
 * The rule STATE: a node that may leave the compiled code has a state, and in a
 * specialized graph so has a generic instruction's node that writes a value;
 * a node's state is of its instruction, with exactly the registers alive
 * before it, in rising order.
 */
static void
ir_verify_state(
	struct ir_verify *verify,
	uint32_t block,
	uint32_t node)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	const struct vm_jit_ir_state *state;
	const uint32_t *set;
	uint32_t marks;
	int needed;
	int good;

	graph = verify->graph;
	made = &graph->nodes[node];
	if (made->state == VM_JIT_IR_NONE) {
		needed = 0;
		marks = vm_jit_ir_marks(made);
		if ((marks & IR_VERIFY_LEAVES) != 0U)
			needed = 1;

		/* A specialized graph brings the frame up to a generic instruction's state before its write. */
		if (graph->specialized != 0U &&
		    made->op == VM_JIT_IR_GENERIC &&
		    vm_jit_ir_opcodes[made->opcode].result != 0U)
			needed = 1;

		if (needed)
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_STATE, block, node, made->pc);
		return;
	}

	/* Its state is of its instruction, with what is alive before it. */
	good = 0;
	state = &graph->states[made->state];
	if (state->pc == made->pc && graph->blocks[block].kind == VM_JIT_IR_BLOCK_BODY) {
		set = ir_verify_before(verify, graph->blocks[block].flow, made->pc);
		if (set != NULL)
			good = ir_verify_set_matches(graph, state->first, state->count, set);
	}

	if (!good)
		vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_STATE, block, node, made->pc);
}

/* Gives the registers alive before the instruction at pc of a flow block, or NULL when it has none there. */
static const uint32_t *
ir_verify_before(
	struct ir_verify *verify,
	uint32_t flow_block,
	uint32_t pc)
{
	const struct vm_jit_flow *flow;
	const struct vm_jit_flow_block *block;
	uint32_t at;
	uint32_t index;

	flow = verify->graph->flow;
	block = &flow->blocks[flow_block];
	if (verify->rows_of != flow_block) {
		vm_jit_flow_before(flow, flow_block, verify->rows);
		verify->rows_of = flow_block;
	}

	/* The instruction's row. */
	index = 0;
	for (at = block->start;
	     at < block->end;
	     at += 1U + vm_opcodes[flow->code->words[at]].operand_count) {
		if (at == pc)
			return &verify->rows[(size_t)index * flow->words];
		index++;
	}

	/* The block has no instruction there. */
	return NULL;
}

/* Tells whether a list's registers are exactly those of a set, in rising order. */
static int
ir_verify_set_matches(
	const struct vm_jit_ir *graph,
	uint32_t first,
	uint32_t count,
	const uint32_t *set)
{
	const struct vm_jit_flow *flow;
	uint32_t index;
	uint32_t reg;
	uint32_t previous;
	uint32_t held;
	int in;

	flow = graph->flow;

	/* Each entry: in the set, and after the one before. */
	previous = 0;
	for (index = 0; index < count; index++) {
		reg = graph->entries[first + index].reg;
		if (reg >= flow->code->register_count ||
		    (index > 0U &&
		     reg <= previous))
			return 0;
		in = vm_jit_ir_set_has(set, reg);
		if (!in)
			return 0;
		previous = reg;
	}

	/* The set holds no more than the list. */
	held = 0;
	for (reg = 0; reg < flow->code->register_count; reg++) {
		in = vm_jit_ir_set_has(set, reg);
		if (in)
			held++;
	}

	if (held != count)
		return 0;

	/* Succeeded: they are the same. */
	return 1;
}

/*
 * The rule ARITY: each instruction's node has the arguments its instruction
 * gives, and each typed operation's node the operands of its row.
 */
static void
ir_verify_arity(
	struct ir_verify *verify)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	const struct vm_jit_typed *typed;
	uint32_t node;
	uint32_t expected;

	/* Every node in a block, but the phis and the exits. */
	graph = verify->graph;
	for (node = 0; node < graph->node_count; node++) {
		made = &graph->nodes[node];
		if (made->block == VM_JIT_IR_NONE ||
		    made->op == VM_JIT_IR_PHI ||
		    made->op == VM_JIT_IR_EXITS)
			continue;
		typed = ir_verify_typed(made->op);
		if (typed != NULL)
			expected = typed->operands;
		else if (made->op == VM_JIT_IR_PROJ)
			expected = 1;
		else if (made->op < VM_JIT_IR_GENERIC || made->op == VM_JIT_IR_JUMP)
			expected = 0;
		else
			expected = vm_jit_ir_reads_count(graph->flow->code, made->pc);
		if (made->arg_count != expected)
			vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_ARITY, made->block, node, made->pc);
	}
}

/*
 * The rule ORDER: a node that leaves hands the unit to the interpreter at its
 * instruction, which runs that instruction and those after it.  So in a
 * block's list a node that may leave comes after no effect of its instruction
 * or of a later one, and no effect comes after a node that may leave for a
 * later instruction: the interpreter would do the first effect again and never
 * do the second.
 */
static void
ir_verify_order(
	struct ir_verify *verify)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	uint32_t id;
	uint32_t node;
	uint32_t effect_end;
	uint32_t leave_end;
	uint32_t marks;
	uint32_t writes;
	int effect;
	int wrong;

	/* Each block's list is taken by itself. */
	graph = verify->graph;
	for (id = 0; id < graph->block_count; id++) {
		/* One past the greatest offset of an effect and of a node that may leave; 0 before the first. */
		effect_end = 0;
		leave_end = 0;

		/* Node by node. */
		for (node = graph->blocks[id].first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
			made = &graph->nodes[node];
			if (made->pc == VM_JIT_IR_NONE)
				continue;
			marks = vm_jit_ir_marks(made);
			writes = vm_jit_ir_mem_writes(made);
			effect = 0;
			if ((marks & (VM_JIT_IR_SCRIPT | VM_JIT_IR_FRAME)) != 0U || writes != 0U)
				effect = 1;

			/* A node that may leave: no effect of its instruction or of a later one is done. */
			wrong = 0;
			if ((marks & VM_JIT_IR_EXIT) != 0U && made->pc < effect_end)
				wrong = 1;

			/* An effect: none of a later instruction is done, and nothing may have left for a later one. */
			if (effect &&
			    (made->pc + 1U < effect_end || made->pc + 1U < leave_end))
				wrong = 1;
			if (wrong)
				vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_ORDER, id, node, made->pc);

			/* What the nodes after it are held to. */
			if ((marks & VM_JIT_IR_EXIT) != 0U && made->pc >= leave_end)
				leave_end = made->pc + 1U;
			if (effect && made->pc >= effect_end)
				effect_end = made->pc + 1U;
		}
	}
}

/*
 * The rule CHECKS: the checks of boxed values that are there are those made,
 * less those the typing of the phis made needless.  A check of a boxed value
 * stays whether its result is used or not.
 */
static void
ir_verify_checks(
	struct ir_verify *verify)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_typed *typed;
	uint32_t id;
	uint32_t node;
	uint32_t found;

	/* Count the checks there are. */
	graph = verify->graph;
	found = 0;
	for (id = 0; id < graph->block_count; id++) {
		/* Node by node. */
		for (node = graph->blocks[id].first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
			typed = ir_verify_typed(graph->nodes[node].op);
			if (typed != NULL && typed->takes[0] == VM_JIT_REPR_BOXED && typed->leaves != 0U)
				found++;
		}
	}

	/* As many as were made and not folded away. */
	if (graph->checks_folded > graph->checks_made || found != graph->checks_made - graph->checks_folded)
		vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_CHECKS, VM_JIT_IR_NONE, VM_JIT_IR_NONE, VM_JIT_IR_NONE);
}

/*
 * The rule HELD: a typed value that a node's argument or state, or a block's
 * end, uses outside the block that defines it is at the end of every
 * predecessor of the using block, and a phi's typed argument is defined by
 * the predecessor it comes from or is at that one's end.  So a typed value
 * lives only where a register carries it from block to block.  The lives of
 * opt-slots.c, which lengthens none of them over a loop, are right only by
 * this rule.
 */
static void
ir_verify_kept(
	struct ir_verify *verify)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *block;
	const struct vm_jit_ir_node *made;
	const struct vm_jit_ir_state *state;
	uint32_t id;
	uint32_t node;
	uint32_t index;
	uint32_t value;

	/* Each block, with what all its predecessors end with counted first. */
	graph = verify->graph;
	for (id = 0; id < graph->block_count; id++) {
		block = &graph->blocks[id];
		ir_verify_kept_count(verify, id);

		/* The arguments and the states of its nodes. */
		for (node = block->first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
			made = &graph->nodes[node];
			for (index = 0; index < made->arg_count; index++) {
				if (made->op == VM_JIT_IR_PHI) {
					ir_verify_kept_argument(verify, id, node, index);
				} else {
					value = graph->args[made->args + index];
					ir_verify_kept_value(verify, id, value, node, made->pc);
				}
			}
			if (made->state == VM_JIT_IR_NONE)
				continue;
			state = &graph->states[made->state];
			for (index = 0; index < state->count; index++) {
				value = graph->entries[state->first + index].value;
				ir_verify_kept_value(verify, id, value, node, made->pc);
			}
		}

		/* The values its end keeps. */
		for (index = 0; index < block->out_count; index++) {
			value = graph->entries[block->outs + index].value;
			ir_verify_kept_value(verify, id, value, value, block->pc);
		}
	}
}

/* Counts, for each value, the predecessors of a block, in their order, whose ends keep it. */
static void
ir_verify_kept_count(
	struct ir_verify *verify,
	uint32_t block)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *owner;
	const struct vm_jit_ir_block *pred;
	uint32_t edge;
	uint32_t index;
	uint32_t value;

	graph = verify->graph;
	owner = &graph->blocks[block];
	for (edge = 0; edge < owner->pred_count; edge++) {
		pred = &graph->blocks[graph->preds[owner->preds + edge]];

		/* A value goes on counting while every edge so far ends with it, once an edge. */
		for (index = 0; index < pred->out_count; index++) {
			value = graph->entries[pred->outs + index].value;
			if (edge == 0U) {
				verify->kept_in[value] = block + 1U;
				verify->kept[value] = 1;
			} else if (verify->kept_in[value] == block + 1U && verify->kept[value] == edge) {
				verify->kept[value] = edge + 1U;
			}
		}
	}
}

/* The rule HELD for one use of a value in a block: defined there, or at the end of every predecessor. */
static void
ir_verify_kept_value(
	struct ir_verify *verify,
	uint32_t block,
	uint32_t value,
	uint32_t node,
	uint32_t pc)
{
	const struct vm_jit_ir *graph;
	uint32_t preds;
	int typed;

	/* Only a typed value of another block has to be carried. */
	graph = verify->graph;
	typed = ir_verify_typed_value(graph, value);
	if (!typed || graph->nodes[value].block == block)
		return;

	preds = graph->blocks[block].pred_count;
	if (preds == 0U || verify->kept_in[value] != block + 1U || verify->kept[value] != preds)
		vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_HELD, block, node, pc);
}

/* The rule HELD for one argument of a phi: defined by the predecessor of its edge, or at that one's end. */
static void
ir_verify_kept_argument(
	struct ir_verify *verify,
	uint32_t block,
	uint32_t node,
	uint32_t index)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *owner;
	const struct vm_jit_ir_block *pred;
	uint32_t value;
	uint32_t from;
	uint32_t at;
	int typed;

	/* A phi with another count of arguments is the rule BLOCK's. */
	graph = verify->graph;
	owner = &graph->blocks[block];
	if (index >= owner->pred_count)
		return;
	value = graph->args[graph->nodes[node].args + index];
	from = graph->preds[owner->preds + index];
	typed = ir_verify_typed_value(graph, value);
	if (!typed || graph->nodes[value].block == from)
		return;

	/* The predecessor's end. */
	pred = &graph->blocks[from];
	for (at = 0; at < pred->out_count; at++) {
		if (graph->entries[pred->outs + at].value == value)
			return;
	}
	vm_jit_ir_report_add(verify->report, VM_JIT_IR_RULE_HELD, block, node, graph->nodes[node].pc);
}

/* Tells whether a value is held typed by the code: of a typed kind and no constant. */
static int
ir_verify_typed_value(
	const struct vm_jit_ir *graph,
	uint32_t value)
{
	const struct vm_jit_ir_node *made;

	/* A constant is made where it is used. */
	made = &graph->nodes[value];
	if (made->op == VM_JIT_IR_INT)
		return 0;

	/* The typed kinds. */
	if (made->repr == VM_JIT_REPR_INT32 || made->repr == VM_JIT_REPR_DOUBLE || made->repr == VM_JIT_REPR_BOOL)
		return 1;

	/* Boxed, or no value. */
	return 0;
}

/*
 * The rule FLOW for one reached block: the registers alive at its end are
 * those its successors give, and going back from them instruction by
 * instruction gives the registers vm_jit_flow_before says are alive before
 * each one, and at last those alive at its start.
 */
static void
ir_verify_flow_block(
	const struct vm_jit_flow *flow,
	uint32_t index,
	uint32_t *sets,
	uint32_t *pcs,
	uint32_t *rows,
	struct vm_jit_ir_report *report)
{
	const struct vm_jit_flow_block *block;
	const uint32_t *live_in;
	const uint32_t *live_out;
	const uint32_t *row;
	uint32_t *out;
	uint32_t count;
	uint32_t at;
	int other;

	block = &flow->blocks[index];
	live_in = &flow->live_in[(size_t)index * flow->words];
	live_out = &flow->live_out[(size_t)index * flow->words];
	out = sets;
	ir_verify_flow_out(flow, index, out);
	other = memcmp(out, live_out, (size_t)flow->words * sizeof(*out));
	if (other != 0)
		vm_jit_ir_report_add(report, VM_JIT_IR_RULE_FLOW, index, VM_JIT_IR_NONE, block->start);

	/* Back from the end it has to the start, beside the sets before each instruction. */
	vm_jit_flow_before(flow, index, rows);
	memcpy(out, live_out, (size_t)flow->words * sizeof(*out));
	count = ir_verify_pcs(flow, block, pcs);

	/* Instruction by instruction, the last first. */
	for (at = count; at > 0U; at--) {
		ir_verify_step_back(flow, block, pcs[at - 1U], out);
		row = &rows[(size_t)(at - 1U) * flow->words];
		other = memcmp(out, row, (size_t)flow->words * sizeof(*out));
		if (other != 0)
			vm_jit_ir_report_add(report, VM_JIT_IR_RULE_FLOW, index, VM_JIT_IR_NONE, pcs[at - 1U]);
	}

	other = memcmp(out, live_in, (size_t)flow->words * sizeof(*out));
	if (other != 0)
		vm_jit_ir_report_add(report, VM_JIT_IR_RULE_FLOW, index, VM_JIT_IR_NONE, block->start);
}

/*
 * Gives the registers a block's successors need: the union of their starts,
 * but the next value's register on the way a for-in or for-of loop goes on,
 * where the instruction writes it.
 */
static void
ir_verify_flow_out(
	const struct vm_jit_flow *flow,
	uint32_t index,
	uint32_t *out)
{
	const struct vm_jit_flow_block *block;
	const struct vm_jit_ir_opcode *info;
	const uint32_t *words;
	const uint32_t *from;
	uint32_t edge;
	uint32_t word;
	uint32_t reg;
	uint32_t bits;

	block = &flow->blocks[index];
	words = flow->code->words;
	info = &vm_jit_ir_opcodes[words[block->last]];

	/* The union of the successors' starts. */
	memset(out, 0, (size_t)flow->words * sizeof(*out));
	for (edge = 0; edge < block->succ_count; edge++) {
		from = &flow->live_in[(size_t)block->succ[edge] * flow->words];

		/* Word by word. */
		for (word = 0; word < flow->words; word++) {
			bits = from[word];
			if (edge == 0U && info->flow == VM_JIT_FLOW_NEXT) {
				reg = words[block->last + info->result];
				if (reg / IR_VERIFY_BITS == word)
					bits &= ~(1U << (reg % IR_VERIFY_BITS));
			}

			out[word] |= bits;
		}
	}
}

/* Writes the offsets of a block's instructions, and gives how many they are. */
static uint32_t
ir_verify_pcs(
	const struct vm_jit_flow *flow,
	const struct vm_jit_flow_block *block,
	uint32_t *pcs)
{
	uint32_t pc;
	uint32_t count;

	/* Instruction after instruction. */
	count = 0;
	for (pc = block->start;
	     pc < block->end && count < flow->insns_most;
	     pc += 1U + vm_opcodes[flow->code->words[pc]].operand_count) {
		pcs[count] = pc;
		count++;
	}

	/* Gives how many there are. */
	return count;
}

/*
 * Takes the set of the registers alive after an instruction to the set alive
 * before it: what it writes goes, what it reads comes, and, when it may
 * throw, what its handler needs but the exception's register.
 */
static void
ir_verify_step_back(
	const struct vm_jit_flow *flow,
	const struct vm_jit_flow_block *block,
	uint32_t pc,
	uint32_t *set)
{
	const struct vm_jit_ir_opcode *info;
	const struct vm_handler *handler;
	const uint32_t *words;
	const uint32_t *caught;
	uint32_t operand;
	uint32_t reg;
	uint32_t first;
	uint32_t count;
	uint32_t word;
	uint32_t bits;
	uint32_t target;

	words = flow->code->words;
	info = &vm_jit_ir_opcodes[words[pc]];

	/* Written; a for-in or for-of step writes its register on one way only, taken at the block's end. */
	if (info->flow != VM_JIT_FLOW_NEXT) {
		if (info->result != 0U) {
			reg = words[pc + info->result];
			set[reg / IR_VERIFY_BITS] &= ~(1U << (reg % IR_VERIFY_BITS));
		}

		if (info->second != 0U) {
			reg = words[pc + info->second];
			set[reg / IR_VERIFY_BITS] &= ~(1U << (reg % IR_VERIFY_BITS));
		}
	}

	/* Read: the operands, and the range. */
	for (operand = 1; operand <= VM_OPERANDS_MAX; operand++) {
		if ((info->reads & (1U << (operand - 1U))) == 0U)
			continue;
		reg = words[pc + operand];
		set[reg / IR_VERIFY_BITS] |= 1U << (reg % IR_VERIFY_BITS);
	}

	if (info->range != 0U) {
		first = words[pc + info->range];
		count = words[pc + info->range + 1U];

		/* Register by register of the range. */
		for (reg = first; reg < first + count; reg++)
			set[reg / IR_VERIFY_BITS] |= 1U << (reg % IR_VERIFY_BITS);
	}

	/* A throw goes to the handler, which has its exception written. */
	if ((info->marks & VM_JIT_IR_THROW) == 0U || block->handler == VM_JIT_IR_NONE)
		return;
	handler = &flow->code->handlers[block->handler];
	target = flow->block_of[handler->handler];
	caught = &flow->live_in[(size_t)target * flow->words];

	/* What the handler reads, but for the register the exception goes into. */
	reg = handler->exception_register;
	for (word = 0; word < flow->words; word++) {
		bits = caught[word];
		if (reg / IR_VERIFY_BITS == word)
			bits &= ~(1U << (reg % IR_VERIFY_BITS));
		set[word] |= bits;
	}
}
