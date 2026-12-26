/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The machine code of a version of a unit, from the graph of one entry and
 * the graph's plan (opt.h).
 *
 * The blocks are written in the order of their ids.  An instruction done as
 * the interpreter does it is written by its baseline template (baseline.h),
 * with the comparisons kept from jumping on (no_fuse) and the head of the
 * next instruction bound right after it, where the template's cold path comes
 * back.  An instruction with no template is run by its own function, a typed
 * operation by its machine code (typed-direct.c) or else its function.  The
 * writes and the copies of the plan are written as they are: nothing is
 * decided here again.  No value of the frame is held in a machine register
 * from one node to the next; the typed values are in the plan's slots of the
 * native frame.
 *
 * The layout: the prologue, which jumps to the address it is given; the
 * entry, which takes the slots below the native frame; the blocks; the cold
 * paths left; the way into another unit; the copies of the edges that a
 * conditional branch goes to; the exits' stubs and the call of vm_jit_leave;
 * the exit, which gives the slots back and falls into the end that every way
 * out shares.  Each way that leaves the code or goes on in another unit gives
 * the slots back once.  No way goes to the step, so the label of the exit to
 * the step is left unbound, and a jump to it fails the version.
 *
 * On a machine with no macro assembler nothing is written.
 */

#include "vm/jit/opt.h"
#include "vm/jit/baseline.h"
#include "vm/jit/typed.h"
#include "vm/bytecode.h"
#include "vm/internal.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The plan's slots are the locals of the native frame. */
_Static_assert(VM_JIT_OPT_SLOTS_MAX <= VM_MASM_LOCALS_MAX, "a plan's slots are within the native frame's locals");

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/* The machine register a cycle of moves is broken with: no move of a list calls a function, so it keeps its value between two. */
#define OPT_LOWER_SCRATCH	VM_MASM_T2

/*
 * One writing of a version's code: the baseline compiler's state that the
 * templates share, what is written from, and the labels the parts of the plan
 * are written at.  It lives for one call of vm_jit_opt_lower.
 */
struct opt_lower {
	struct vm_jit_bl bl;
	const struct vm_jit_ir *graph;
	const struct vm_jit_opt_plan *plan;
	struct vm_jit_opt *version;	/* what the code's exits give vm_jit_leave, NULL once taken */
	vm_masm_label *blocks;		/* by block */
	vm_masm_label *edges;		/* by block: the copies of the edge its conditional branch takes, VM_MASM_NO_LABEL without */
	vm_masm_label *outs;		/* by exit: its stub */
	vm_masm_label leave;		/* the call of vm_jit_leave, with the exit's number in T0 */
	vm_masm_label bare;		/* the end of every way out, once the slots are back */
	uint32_t entry;			/* the offset of the entry, past the prologue */
};

static int opt_lower_version(const struct vm_jit_opt_plan *plan, struct vm_jit_opt **made);
static int opt_lower_begin(struct opt_lower *lower, struct vm_heap *heap, struct vm_code *code);
static int opt_lower_emit(struct opt_lower *lower);
static void opt_lower_block(struct opt_lower *lower, uint32_t block);
static void opt_lower_node(struct opt_lower *lower, uint32_t block, uint32_t node);
static void opt_lower_generic(struct opt_lower *lower, const struct vm_jit_ir_node *made);
static void opt_lower_step(struct opt_lower *lower, uint32_t pc);
static void opt_lower_spend_budget(struct opt_lower *lower);
static void opt_lower_typed(struct opt_lower *lower, uint32_t node, const struct vm_jit_typed *typed);
static void opt_lower_loop(struct opt_lower *lower, uint32_t node);
static void opt_lower_branch(struct opt_lower *lower, uint32_t block, uint32_t node);
static void opt_lower_truth(struct opt_lower *lower, const struct vm_jit_opt_place *place);
static void opt_lower_next(struct opt_lower *lower, uint32_t block, uint32_t node);
static void opt_lower_goto(struct opt_lower *lower, uint32_t block, uint32_t edge);
static uint32_t opt_lower_taken(const struct opt_lower *lower, uint32_t block);
static vm_masm_label opt_lower_target(struct opt_lower *lower, uint32_t block, uint32_t edge);
static void opt_lower_writes(struct opt_lower *lower, const struct vm_jit_opt_writes *writes);
static int opt_lower_forced(const struct opt_lower *lower, uint32_t exit);
static int opt_lower_within(size_t items, uint32_t first, uint32_t count);
static void opt_lower_load(struct opt_lower *lower, enum vm_masm_reg reg, const struct vm_jit_opt_place *place);
static void opt_lower_store(struct opt_lower *lower, const struct vm_jit_opt_place *place);
static void opt_lower_stubs(struct opt_lower *lower);
static void opt_lower_exits(struct opt_lower *lower);
static vm_masm_label opt_lower_out(struct opt_lower *lower, uint32_t exit);
static size_t opt_lower_open(struct opt_lower *lower);
static void opt_lower_close(struct opt_lower *lower, size_t start);
static void opt_lower_operation(struct opt_lower *lower, uint32_t operation, uint32_t slot, vm_masm_label out, int forced);
static void opt_lower_call(struct opt_lower *lower, uint32_t operation, uint32_t slot);
static void opt_lower_take(struct opt_lower *lower, struct vm_jit_opt_code *made);
static void opt_lower_release(struct opt_lower *lower);

/*
 * Writes the machine code of a version from the graph of one of its unit's
 * entries and the graph's plan.
 *
 * Returns 0 with made holding the code and what it needs, not yet placed, or
 * an error with made holding nothing: ENOTSUP for a unit the compilers do not
 * take (among them one vm_jit_ir_refusal gives a reason for, such as one with
 * handlers, a generator or an async function), compilers that are off or an
 * instruction with no function; ENOMEM;
 * E2BIG for code or a branch too far; EINVAL for a graph or a plan that is
 * not the unit's or breaks a rule of the code.
 */
int
vm_jit_opt_lower(
	struct vm_heap *heap,
	struct vm_code *code,
	const struct vm_jit_ir *graph,
	const struct vm_jit_opt_plan *plan,
	struct vm_jit_opt_code *made)
{
	struct opt_lower lower;
	int error;

	/* Nothing is made yet. */
	memset(made, 0, sizeof(*made));

	/* A unit the compilers never take. */
	error = vm_jit_bl_refused(heap, code);
	if (error != 0)
		return error;

	/* A unit no graph is made of, such as one with handlers, has no version either. */
	if (vm_jit_ir_refusal(code, UINT32_MAX) != 0U)
		return ENOTSUP;

	/* The states a graph keeps are those of a graph made with types, of this unit. */
	if (graph->specialized == 0U || graph->flow->code != code)
		return EINVAL;

	/* The plan's tables by node and by block are of this graph's. */
	if (plan->node_count != graph->node_count || plan->block_count != graph->block_count)
		return EINVAL;

	/* The region the code goes to, which decides the form of its calls. */
	error = vm_jit_prepare(heap);
	if (error != 0)
		return error;

	/* What the code's exits read, made first: its address is written into the code. */
	memset(&lower, 0, sizeof(lower));
	lower.graph = graph;
	lower.plan = plan;
	error = opt_lower_version(plan, &lower.version);
	if (error != 0)
		return error;

	/* The tables and the labels, then the code. */
	error = opt_lower_begin(&lower, heap, code);
	if (error == 0)
		error = opt_lower_emit(&lower);

	/* A failure leaves nothing made. */
	if (error != 0) {
		opt_lower_release(&lower);
		return error;
	}

	/* The code and what it needs go to the caller. */
	opt_lower_take(&lower, made);
	opt_lower_release(&lower);

	/* Succeeded: the version's code is written. */
	return 0;
}

#else

/* Writes nothing: there is no macro assembler for this machine. */
int
vm_jit_opt_lower(
	struct vm_heap *heap,
	struct vm_code *code,
	const struct vm_jit_ir *graph,
	const struct vm_jit_opt_plan *plan,
	struct vm_jit_opt_code *made)
{
	UNUSED_PARAMETER(heap);
	UNUSED_PARAMETER(code);
	UNUSED_PARAMETER(graph);
	UNUSED_PARAMETER(plan);

	/* No code. */
	memset(made, 0, sizeof(*made));
	return ENOTSUP;
}

#endif

/*
 * Frees what a version's code that is not placed holds, and leaves it empty.
 * A part its field no longer names (taken over) is not freed.
 */
void
vm_jit_opt_code_release(
	struct vm_jit_opt_code *made)
{
	/* The code, its table and its calls, then what its exits read. */
	free(made->bytes);
	free(made->consts);
	free(made->sites);
	vm_jit_opt_free(made->version);
	memset(made, 0, sizeof(*made));
}

/*
 * Frees a version's exit records and room (NULL for none).  No code that
 * names it may run after.
 */
void
vm_jit_opt_free(
	struct vm_jit_opt *version)
{
	/* Nothing was made. */
	if (version == NULL)
		return;

	/* The tables, then the record. */
	free(version->exits);
	free(version->values);
	free(version->work);
	free(version->consts);
	free(version);
}

#if VM_MASM_ARCH != VM_MASM_ARCH_NONE

/*
 * Makes what the code's exits read: copies of the plan's exit records and
 * values, and room for the values of the record with the most.  Returns 0,
 * ENOMEM, E2BIG for tables past 32 bits, or EINVAL for a record that names
 * values the plan does not have.
 */
static int
opt_lower_version(
	const struct vm_jit_opt_plan *plan,
	struct vm_jit_opt **made)
{
	struct vm_jit_opt *version;
	const struct vm_jit_opt_exit *record;
	size_t exits;
	size_t values;
	size_t index;
	uint32_t most;

	/* The tables' sizes, which the numbers in the code and the records hold in 32 bits. */
	*made = NULL;
	exits = plan->exits.count;
	values = plan->values.count;
	if (exits >= VM_JIT_OPT_NONE || values >= VM_JIT_OPT_NONE)
		return E2BIG;

	/* The record itself. */
	version = calloc(1, sizeof(*version));
	if (version == NULL)
		return ENOMEM;
	version->slots = plan->slot_count;

	/* The exit records, one entry at least so that no table is NULL. */
	version->exits = calloc(exits + 1U, sizeof(*version->exits));
	if (version->exits == NULL) {
		vm_jit_opt_free(version);
		return ENOMEM;
	}
	if (exits != 0U)
		memcpy(version->exits, plan->exits.items, exits * sizeof(*version->exits));
	version->exit_count = (uint32_t)exits;

	/* The values the records name. */
	version->values = calloc(values + 1U, sizeof(*version->values));
	if (version->values == NULL) {
		vm_jit_opt_free(version);
		return ENOMEM;
	}
	if (values != 0U)
		memcpy(version->values, plan->values.items, values * sizeof(*version->values));
	version->value_count = (uint32_t)values;

	/* Every record within the values, and the most values of one, which vm_jit_leave checks by assert alone. */
	most = 0;
	for (index = 0; index < exits; index++) {
		record = &version->exits[index];
		if (record->first > values || record->count > values - record->first) {
			vm_jit_opt_free(version);
			return EINVAL;
		}
		if (record->count > most)
			most = record->count;
	}

	/* The room the values are read into before any register is written. */
	version->work = calloc((size_t)most + 1U, sizeof(*version->work));
	if (version->work == NULL) {
		vm_jit_opt_free(version);
		return ENOMEM;
	}
	version->work_count = most;

	/* Succeeded: what the exits read is made. */
	*made = version;
	return 0;
}

/*
 * Begins the writing: the baseline compiler's state, with no comparison that
 * jumps on and no stress, and every label the plan's parts are written at,
 * far from the start (riscv64's conditional branches reach only 4 KiB).
 */
static int
opt_lower_begin(
	struct opt_lower *lower,
	struct vm_heap *heap,
	struct vm_code *code)
{
	const struct vm_jit_opt_writes *writes;
	struct vm_jit_bl *bl;
	size_t blocks;
	size_t exits;
	uint32_t block;
	uint32_t edge;
	uint32_t index;
	int error;

	/* The templates' state, which this writing shares. */
	bl = &lower->bl;
	error = vm_jit_bl_begin(bl, heap, code);
	if (error != 0)
		return error;
	bl->no_fuse = 1;
	bl->stress = 0;

	/* The labels' tables. */
	blocks = (size_t)lower->graph->block_count + 1U;
	exits = (size_t)lower->version->exit_count + 1U;
	lower->blocks = malloc(blocks * sizeof(*lower->blocks));
	if (lower->blocks == NULL)
		return ENOMEM;
	lower->edges = malloc(blocks * sizeof(*lower->edges));
	if (lower->edges == NULL)
		return ENOMEM;
	lower->outs = malloc(exits * sizeof(*lower->outs));
	if (lower->outs == NULL)
		return ENOMEM;

	/* A label for each block, and one for the copies of an edge a conditional branch takes when it has some. */
	for (block = 0; block < lower->graph->block_count; block++) {
		lower->blocks[block] = vm_masm_label_new(&bl->masm);
		lower->edges[block] = VM_MASM_NO_LABEL;
		edge = opt_lower_taken(lower, block);
		if (edge == VM_JIT_IR_NONE)
			continue;
		writes = &lower->plan->blocks[block].edges[edge];
		if (writes->convert_count != 0U || writes->move_count != 0U)
			lower->edges[block] = vm_masm_label_new(&bl->masm);
	}

	/* The exits' stubs, the leave and the end. */
	for (index = 0; index < lower->version->exit_count; index++)
		lower->outs[index] = vm_masm_label_new(&bl->masm);
	lower->leave = vm_masm_label_new(&bl->masm);
	lower->bare = vm_masm_label_new(&bl->masm);
	vm_masm_far_labels(&bl->masm);

	/* A failure of the assembler is the writing's. */
	if (bl->masm.error != 0)
		return bl->masm.error;

	/* Succeeded: the labels are made. */
	return 0;
}

/* Writes the whole code and resolves its branches: 0, or the assembler's error. */
static int
opt_lower_emit(
	struct opt_lower *lower)
{
	struct vm_jit_bl *bl;
	struct vm_masm *m;
	uint32_t block;
	int error;

	/* The prologue, which jumps to the address it is given, then the entry, which takes the slots. */
	bl = &lower->bl;
	m = &bl->masm;
	vm_masm_prologue(m);
	lower->entry = (uint32_t)vm_masm_offset(m);
	vm_masm_frame_take(m, lower->plan->slot_count);

	/* The blocks, in the order of their ids. */
	for (block = 0; block < lower->graph->block_count && m->error == 0; block++)
		opt_lower_block(lower, block);

	/* What runs seldom: the cold paths left, the way into another unit, the edges' copies, the exits. */
	vm_jit_bl_flush_slows(bl);
	vm_jit_bl_emit_enter(bl, lower->plan->slot_count, lower->bare);
	opt_lower_stubs(lower);
	opt_lower_exits(lower);

	/* What the system unwinds the version's frame by. */
	bl->unwind = vm_masm_unwind(m);

	/* The branches to their labels. */
	error = vm_masm_finish(m);
	if (error != 0)
		return error;

	/* Succeeded: the code is whole. */
	return 0;
}

/* Writes a block's label and its nodes; its last one goes on to the successors. */
static void
opt_lower_block(
	struct opt_lower *lower,
	uint32_t block)
{
	const struct vm_jit_ir_block *owner;
	uint32_t node;
	uint32_t last;

	/* Its place, then each node. */
	owner = &lower->graph->blocks[block];
	vm_masm_bind(&lower->bl.masm, lower->blocks[block]);
	for (node = owner->first; node != VM_JIT_IR_NONE; node = lower->graph->nodes[node].next)
		opt_lower_node(lower, block, node);

	/* A block that does not end with a way out of it would run into the next one. */
	last = VM_JIT_IR_NOTHING;
	if (owner->last != VM_JIT_IR_NONE)
		last = lower->graph->nodes[owner->last].op;
	switch (last) {
	case VM_JIT_IR_JUMP:
	case VM_JIT_IR_BRANCH:
	case VM_JIT_IR_NEXT:
	case VM_JIT_IR_RETURN:
	case VM_JIT_IR_THROWS:
	case VM_JIT_IR_LEAVE:
		break;
	default:
		vm_masm_fail(&lower->bl.masm, EINVAL);
		break;
	}
}

/* Writes one node: its writes into the frame, then what it does. */
static void
opt_lower_node(
	struct opt_lower *lower,
	uint32_t block,
	uint32_t node)
{
	const struct vm_jit_ir_node *made;
	const struct vm_jit_typed *typed;
	size_t start;

	/* A typed operation, whatever its op. */
	made = &lower->graph->nodes[node];
	typed = vm_jit_typed_op(made->op);
	if (typed != NULL) {
		opt_lower_writes(lower, &lower->plan->nodes[node].writes);
		opt_lower_typed(lower, node, typed);
		return;
	}

	/* A conditional jump takes its truth before its writes. */
	if (made->op == VM_JIT_IR_BRANCH) {
		opt_lower_branch(lower, block, node);
		return;
	}

	/* The others write first. */
	opt_lower_writes(lower, &lower->plan->nodes[node].writes);

	/* Then do what they are. */
	switch (made->op) {
	case VM_JIT_IR_PHI:
	case VM_JIT_IR_ENTRY:
	case VM_JIT_IR_UNDEFINED:
	case VM_JIT_IR_EMPTY:
	case VM_JIT_IR_INT:
	case VM_JIT_IR_POOL:
	case VM_JIT_IR_PROJ:
		/* Its value is in the frame or a slot already, or is made where it is used. */
		break;
	case VM_JIT_IR_LOOP:
		opt_lower_loop(lower, node);
		break;
	case VM_JIT_IR_GENERIC:
		opt_lower_generic(lower, made);
		break;
	case VM_JIT_IR_CALL:
	case VM_JIT_IR_CONSTRUCT:
		/*
		 * A callee in a frame of its own leaves by the exit with RET,
		 * which goes on in its code.  The caller goes on after it in
		 * its baseline code, so a budget that waits for a loop's head
		 * is spent first: the next one enters its version again.
		 */
		start = opt_lower_open(lower);
		opt_lower_spend_budget(lower);
		opt_lower_close(lower, start);
		opt_lower_step(lower, made->pc);
		break;
	case VM_JIT_IR_JUMP:
		opt_lower_goto(lower, block, 0);
		break;
	case VM_JIT_IR_NEXT:
		opt_lower_next(lower, block, node);
		break;
	case VM_JIT_IR_RETURN:
	case VM_JIT_IR_THROWS:
	case VM_JIT_IR_LEAVE:
		/* The function never goes on; a block that did would end its run with an error. */
		opt_lower_step(lower, made->pc);
		vm_masm_mov_imm32(&lower->bl.masm, VM_MASM_RET, EINVAL);
		vm_masm_jump(&lower->bl.masm, lower->bl.exit);
		break;
	default:
		vm_masm_fail(&lower->bl.masm, EINVAL);
		break;
	}
}

/*
 * Writes a budget of 0 over one of 1 into the unit the run is in, so that the
 * head of a loop the unit comes to next in its baseline code enters its
 * version.  Any other budget still counts, for a unit with no version of a
 * loop to enter.
 */
static void
opt_lower_spend_budget(
	struct opt_lower *lower)
{
	struct vm_masm *m;
	vm_masm_label kept;

	/* As the loop head's template reads and writes it. */
	m = &lower->bl.masm;
	kept = vm_masm_label_new(m);
	vm_masm_load64(m, VM_MASM_T1, VM_MASM_RUN, (int32_t)offsetof(struct interpreter, code));
	vm_masm_load32s(m, VM_MASM_T2, VM_MASM_T1, (int32_t)offsetof(struct vm_code, jit_budget));
	vm_masm_branch_imm(m, VM_MASM_NE, VM_MASM_T2, 1, kept);
	vm_masm_mov_imm32(m, VM_MASM_T2, 0);
	vm_masm_store32(m, VM_MASM_T2, VM_MASM_T1, (int32_t)offsetof(struct vm_code, jit_budget));
	vm_masm_bind(m, kept);
}

/*
 * Writes an instruction done as the interpreter does it: its template, else
 * its function.  The head of the next instruction is bound right after, where
 * the template's cold path comes back.
 */
static void
opt_lower_generic(
	struct opt_lower *lower,
	const struct vm_jit_ir_node *made)
{
	struct vm_jit_bl *bl;
	const uint32_t *op;
	size_t start;
	uint32_t next;
	int result;

	/* A jump or a loop's step goes elsewhere, and has a node of its own: one here is wrong. */
	bl = &lower->bl;
	op = &bl->words[made->pc];
	switch (op[0]) {
	case VM_OP_JUMP:
	case VM_OP_JUMP_IF_TRUE:
	case VM_OP_JUMP_IF_FALSE:
	case VM_OP_FOR_IN_NEXT:
	case VM_OP_FOR_OF_NEXT:
		vm_masm_fail(&bl->masm, EINVAL);
		return;
	default:
		break;
	}

	/* The template, else the function. */
	start = opt_lower_open(lower);
	result = vm_jit_bl_template(bl, made->pc, op);
	if (result == VM_JIT_BL_STEP)
		vm_jit_bl_step(bl, made->pc);
	opt_lower_close(lower, start);

	/* Where the cold path goes on. */
	next = made->pc + 1U + vm_opcodes[op[0]].operand_count;
	if (next < bl->word_count)
		vm_masm_bind(&bl->masm, bl->heads[next]);
}

/* Writes the call of the function of the instruction at pc. */
static void
opt_lower_step(
	struct opt_lower *lower,
	uint32_t pc)
{
	size_t start;

	/* The call, with what it does with each status. */
	start = opt_lower_open(lower);
	vm_jit_bl_step(&lower->bl, pc);
	opt_lower_close(lower, start);
}

/*
 * Writes a typed operation: its operands into T0 and T1, its function, which
 * writes the node's slot, and the way to its exit when it does not take them.
 */
static void
opt_lower_typed(
	struct opt_lower *lower,
	uint32_t node,
	const struct vm_jit_typed *typed)
{
	const struct vm_jit_opt_node *planned;
	const struct vm_jit_opt_place *place;
	struct vm_masm *m;
	vm_masm_label out;
	size_t start;
	uint32_t slot;
	int forced;

	/* The plan of the operation: its operands, its slot and, when it may leave, its exit. */
	m = &lower->bl.masm;
	planned = &lower->plan->nodes[node];
	slot = lower->plan->slot[node];
	if (planned->operand_count != typed->operands ||
	    !opt_lower_within(lower->plan->operands.count, planned->first_operand, planned->operand_count) ||
	    slot == VM_JIT_OPT_NONE ||
	    (typed->leaves != 0U && planned->exit == VM_JIT_OPT_NONE)) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* The operands. */
	start = opt_lower_open(lower);
	place = wb_vector_at(&lower->plan->operands, planned->first_operand);
	opt_lower_load(lower, VM_MASM_T0, place);
	if (typed->operands == 2U) {
		place = wb_vector_at(&lower->plan->operands, planned->first_operand + 1U);
		opt_lower_load(lower, VM_MASM_T1, place);
	}

	/* The operation, with the exit it goes to when it leaves, or always when the exit is forced. */
	out = VM_MASM_NO_LABEL;
	forced = 0;
	if (planned->exit != VM_JIT_OPT_NONE) {
		out = opt_lower_out(lower, planned->exit);
		forced = opt_lower_forced(lower, planned->exit);
	}
	opt_lower_operation(lower, lower->graph->nodes[node].op, slot, out, forced);
	opt_lower_close(lower, start);
}

/*
 * Writes a loop's head: a task asked to end leaves by the node's exit, and the
 * interpreter's head looks at the rest.  The budget is not taken here: the
 * head the exit goes to takes it.
 */
static void
opt_lower_loop(
	struct opt_lower *lower,
	uint32_t node)
{
	vm_masm_label out;
	size_t start;
	uint32_t exit;

	/* The request, or the exit alone when it is forced. */
	exit = lower->plan->nodes[node].exit;
	out = opt_lower_out(lower, exit);
	start = opt_lower_open(lower);
	if (opt_lower_forced(lower, exit))
		vm_masm_jump(&lower->bl.masm, out);
	else
		vm_jit_bl_branch_terminate(&lower->bl, out);
	opt_lower_close(lower, start);
}

/*
 * Writes a conditional jump: the truth of a boxed operand into the truth slot
 * first, then the writes, then the branch on the truth.
 */
static void
opt_lower_branch(
	struct opt_lower *lower,
	uint32_t block,
	uint32_t node)
{
	const struct vm_jit_ir_node *made;
	const struct vm_jit_opt_node *planned;
	const struct vm_jit_opt_place *place;
	struct vm_masm *m;
	size_t start;
	uint32_t value;
	uint32_t truth;
	uint32_t taken;

	/* Its one operand, and two ways on, at the end of its block (which gives the branch its edge). */
	m = &lower->bl.masm;
	made = &lower->graph->nodes[node];
	planned = &lower->plan->nodes[node];
	if (planned->operand_count != 1U ||
	    !opt_lower_within(lower->plan->operands.count, planned->first_operand, planned->operand_count) ||
	    lower->graph->blocks[block].succ_count != 2U ||
	    lower->graph->blocks[block].last != node) {
		vm_masm_fail(m, EINVAL);
		return;
	}
	place = wb_vector_at(&lower->plan->operands, planned->first_operand);

	/* A boxed value's truth goes into the truth slot; a typed truth is in its own slot. */
	value = lower->graph->args[made->args];
	if (lower->graph->nodes[value].repr == VM_JIT_REPR_BOXED) {
		opt_lower_truth(lower, place);
		truth = lower->plan->truth_slot;
	} else if (place->kind == VM_JIT_OPT_PLACE_SLOT) {
		truth = place->where;
	} else {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* The frame made for both ways. */
	opt_lower_writes(lower, &planned->writes);

	/* A true value goes by the branch, a false one falls to the other way. */
	taken = opt_lower_taken(lower, block);
	start = opt_lower_open(lower);
	vm_masm_load_local(m, VM_MASM_T0, truth);
	vm_masm_branch32_imm(m, VM_MASM_NE, VM_MASM_T0, 0, opt_lower_target(lower, block, taken));
	opt_lower_close(lower, start);
	opt_lower_goto(lower, block, 1U - taken);
}

/* Writes the truth (1 or 0) of the boxed value at a place into the truth slot. */
static void
opt_lower_truth(
	struct opt_lower *lower,
	const struct vm_jit_opt_place *place)
{
	struct vm_masm *m;
	vm_masm_label is_true;
	vm_masm_label is_false;
	vm_masm_label done;
	size_t start;

	/* The value, and the baseline's way to its truth. */
	m = &lower->bl.masm;
	start = opt_lower_open(lower);
	opt_lower_load(lower, VM_MASM_T0, place);
	is_true = vm_masm_label_new(m);
	is_false = vm_masm_label_new(m);
	done = vm_masm_label_new(m);
	vm_jit_bl_truth(&lower->bl, is_true, is_false);

	/* Each way writes its number. */
	vm_masm_bind(m, is_true);
	vm_masm_mov_imm32(m, VM_MASM_T0, 1);
	vm_masm_jump(m, done);
	vm_masm_bind(m, is_false);
	vm_masm_mov_imm32(m, VM_MASM_T0, 0);
	vm_masm_bind(m, done);
	vm_masm_store_local(m, VM_MASM_T0, lower->plan->truth_slot);
	opt_lower_close(lower, start);
}

/*
 * Writes a for-in or for-of loop's step: the function of the instruction, which
 * goes to the end's way on INTERPRETER_JUMP and else on to the edge block.
 */
static void
opt_lower_next(
	struct opt_lower *lower,
	uint32_t block,
	uint32_t node)
{
	struct vm_jit_bl *bl;
	const uint32_t *op;
	vm_masm_label done;
	vm_masm_label kept;
	size_t start;
	uint32_t pc;
	uint32_t target;

	/* The step, with the way on and the way out of the loop. */
	bl = &lower->bl;
	pc = lower->graph->nodes[node].pc;
	op = &bl->words[pc];
	if (lower->graph->blocks[block].succ_count != 2U ||
	    lower->graph->blocks[block].last != node ||
	    (op[0] != VM_OP_FOR_IN_NEXT && op[0] != VM_OP_FOR_OF_NEXT)) {
		vm_masm_fail(&bl->masm, EINVAL);
		return;
	}
	done = opt_lower_target(lower, block, opt_lower_taken(lower, block));

	/*
	 * The function's call takes its jump's target from the head's label,
	 * which the end's way is given for the call.
	 */
	target = pc + op[3];
	start = opt_lower_open(lower);
	kept = bl->heads[target];
	bl->heads[target] = done;
	vm_jit_bl_step(bl, pc);
	bl->heads[target] = kept;
	opt_lower_close(lower, start);

	/* The next value's way. */
	opt_lower_goto(lower, block, 0);
}

/* Writes the copies of a block's edge and goes on to its successor, by falling into it when it comes next. */
static void
opt_lower_goto(
	struct opt_lower *lower,
	uint32_t block,
	uint32_t edge)
{
	const struct vm_jit_ir_block *owner;
	uint32_t next;

	/* A successor there is. */
	owner = &lower->graph->blocks[block];
	if (edge >= owner->succ_count) {
		vm_masm_fail(&lower->bl.masm, EINVAL);
		return;
	}

	/* The copies, then the jump unless the successor is written right after. */
	next = owner->succ[edge];
	opt_lower_writes(lower, &lower->plan->blocks[block].edges[edge]);
	if (next != block + 1U)
		vm_masm_jump(&lower->bl.masm, lower->blocks[next]);
}

/*
 * Gives which successor a block's last node reaches by a conditional branch:
 * a jump's on a true value, a loop's step's past its end, VM_JIT_IR_NONE for
 * the other nodes.
 */
static uint32_t
opt_lower_taken(
	const struct opt_lower *lower,
	uint32_t block)
{
	const struct vm_jit_ir_block *owner;
	const struct vm_jit_ir_node *made;

	/* The block's last node. */
	owner = &lower->graph->blocks[block];
	if (owner->last == VM_JIT_IR_NONE || owner->succ_count != 2U)
		return VM_JIT_IR_NONE;
	made = &lower->graph->nodes[owner->last];

	/* The successors are the next instruction's, then the target's. */
	if (made->op == VM_JIT_IR_NEXT)
		return 1;
	if (made->op != VM_JIT_IR_BRANCH)
		return VM_JIT_IR_NONE;
	if (made->opcode == VM_OP_JUMP_IF_TRUE)
		return 1;

	/* A jump if false goes to its target on a false value: a true one goes on. */
	return 0;
}

/* Gives where a conditional branch goes for a successor: the edge's copies when it has some, else the successor. */
static vm_masm_label
opt_lower_target(
	struct opt_lower *lower,
	uint32_t block,
	uint32_t edge)
{
	if (lower->edges[block] != VM_MASM_NO_LABEL)
		return lower->edges[block];

	/* No copy: the successor itself. */
	return lower->blocks[lower->graph->blocks[block].succ[edge]];
}

/*
 * Writes a list of the plan's writes: every conversion's call into its
 * temporary, then every move, each in its order and each as one thing before
 * which an island may come.
 */
static void
opt_lower_writes(
	struct opt_lower *lower,
	const struct vm_jit_opt_writes *writes)
{
	const struct vm_jit_opt_convert *convert;
	const struct vm_jit_opt_move *move;
	const struct vm_jit_typed *typed;
	struct vm_masm *m;
	size_t start;
	uint32_t index;

	/* A list within the plan's conversions and moves. */
	m = &lower->bl.masm;
	if (!opt_lower_within(lower->plan->converts.count, writes->first_convert, writes->convert_count) ||
	    !opt_lower_within(lower->plan->moves.count, writes->first_move, writes->move_count)) {
		vm_masm_fail(m, EINVAL);
		return;
	}

	/* The conversions, which call functions, before any move. */
	for (index = 0; index < writes->convert_count; index++) {
		/* A conversion is a typed operation of one operand that never leaves. */
		convert = wb_vector_at(&lower->plan->converts, writes->first_convert + index);
		typed = vm_jit_typed_op(convert->operation);
		if (typed == NULL || typed->leaves != 0U || typed->operands != 1U) {
			vm_masm_fail(m, EINVAL);
			return;
		}

		start = opt_lower_open(lower);
		vm_masm_load_local(m, VM_MASM_T0, convert->from);
		opt_lower_operation(lower, convert->operation, convert->to, VM_MASM_NO_LABEL, 0);
		opt_lower_close(lower, start);
	}

	/* The moves, none of which calls. */
	for (index = 0; index < writes->move_count; index++) {
		move = wb_vector_at(&lower->plan->moves, writes->first_move + index);
		start = opt_lower_open(lower);
		opt_lower_load(lower, VM_MASM_T0, &move->from);
		opt_lower_store(lower, &move->to);
		opt_lower_close(lower, start);
	}
}

/*
 * Writes a typed operation whose operands are in T0 and T1 (T1 not set for one
 * operand): the result goes to its slot, unless it leaves to out
 * (VM_MASM_NO_LABEL when it never does), which a forced exit goes to at once.
 * As machine code the result is made in T2; else its function writes the slot.
 */
static void
opt_lower_operation(
	struct opt_lower *lower,
	uint32_t operation,
	uint32_t slot,
	vm_masm_label out,
	int forced)
{
	const struct vm_jit_typed *typed;
	struct vm_masm *m;
	vm_jit_typed_direct direct;
	int is_direct;

	/* Machine code: the slot is written only past the way out. */
	m = &lower->bl.masm;
	is_direct = vm_jit_typed_is_direct(&lower->bl.heap->jit.config, operation);
	if (is_direct) {
		direct = vm_jit_typed_direct_of(operation);
		direct(&lower->bl, VM_MASM_T2, VM_MASM_T0, VM_MASM_T1, out);
		if (forced)
			vm_masm_jump(m, out);
		else
			vm_masm_store_local(m, VM_MASM_T2, slot);
		return;
	}

	/* The function, which takes 0 as the second operand of an operation of one. */
	typed = vm_jit_typed_op(operation);
	if (typed == NULL) {
		vm_masm_fail(m, EINVAL);
		return;
	}
	if (typed->operands == 1U)
		vm_masm_mov_imm32(m, VM_MASM_T1, 0);
	opt_lower_call(lower, operation, slot);

	/* The exit, when the operation left, or always when the exit is forced. */
	if (out == VM_MASM_NO_LABEL)
		return;
	if (forced)
		vm_masm_jump(m, out);
	else
		vm_masm_branch32_imm(m, VM_MASM_NE, VM_MASM_RET, 0, out);
}

/* Tells whether an exit's record is forced. */
static int
opt_lower_forced(
	const struct opt_lower *lower,
	uint32_t exit)
{
	/* A number that is no exit is refused by its label, not here. */
	if (exit >= lower->version->exit_count)
		return 0;

	/* The record's mark. */
	if (lower->version->exits[exit].forced != 0U)
		return 1;

	/* Not forced. */
	return 0;
}

/* Tells whether the count items from first are all within a table of items. */
static int
opt_lower_within(
	size_t items,
	uint32_t first,
	uint32_t count)
{
	/* The first of them, then the rest from there. */
	if (first > items)
		return 0;
	if (count > items - first)
		return 0;

	/* All within. */
	return 1;
}

/* Writes the read of a place's 64 bits into a register; it loses no other. */
static void
opt_lower_load(
	struct opt_lower *lower,
	enum vm_masm_reg reg,
	const struct vm_jit_opt_place *place)
{
	struct vm_masm *m;

	/* By where the value is. */
	m = &lower->bl.masm;
	switch (place->kind) {
	case VM_JIT_OPT_PLACE_REGISTER:
		vm_jit_bl_load(&lower->bl, reg, place->where);
		break;
	case VM_JIT_OPT_PLACE_SLOT:
		vm_masm_load_local(m, reg, place->where);
		break;
	case VM_JIT_OPT_PLACE_SCRATCH:
		vm_masm_mov(m, reg, OPT_LOWER_SCRATCH);
		break;
	case VM_JIT_OPT_PLACE_BITS:
		vm_masm_mov_imm(m, reg, (int64_t)place->bits);
		break;
	case VM_JIT_OPT_PLACE_POOL:
		/* The unit's constant, read when the code runs. */
		vm_jit_bl_load_constant(&lower->bl, reg, place->where);
		break;
	default:
		vm_masm_fail(m, EINVAL);
		break;
	}
}

/* Writes T0's 64 bits into a place. */
static void
opt_lower_store(
	struct opt_lower *lower,
	const struct vm_jit_opt_place *place)
{
	struct vm_masm *m;

	/* A register of the frame, a slot or the scratch register; a value made where it is used is written nowhere. */
	m = &lower->bl.masm;
	switch (place->kind) {
	case VM_JIT_OPT_PLACE_REGISTER:
		vm_jit_bl_store(&lower->bl, VM_MASM_T0, place->where);
		break;
	case VM_JIT_OPT_PLACE_SLOT:
		vm_masm_store_local(m, VM_MASM_T0, place->where);
		break;
	case VM_JIT_OPT_PLACE_SCRATCH:
		vm_masm_mov(m, OPT_LOWER_SCRATCH, VM_MASM_T0);
		break;
	default:
		vm_masm_fail(m, EINVAL);
		break;
	}
}

/* Writes the copies of the edges that conditional branches go to, each with its jump to the successor. */
static void
opt_lower_stubs(
	struct opt_lower *lower)
{
	uint32_t block;
	uint32_t edge;

	/* Each block whose taken edge has copies. */
	for (block = 0; block < lower->graph->block_count; block++) {
		if (lower->edges[block] == VM_MASM_NO_LABEL)
			continue;
		edge = opt_lower_taken(lower, block);
		vm_masm_bind(&lower->bl.masm, lower->edges[block]);
		opt_lower_writes(lower, &lower->plan->blocks[block].edges[edge]);
		vm_masm_jump(&lower->bl.masm, lower->blocks[lower->graph->blocks[block].succ[edge]]);
	}
}

/*
 * Writes the exits: each one's stub with its number, the call of vm_jit_leave,
 * which restores the frame, and the exit that gives the slots back and ends
 * the code.  Every other way out with RET comes to that exit too.
 */
static void
opt_lower_exits(
	struct opt_lower *lower)
{
	struct vm_masm_arg args[4];
	struct vm_jit_bl *bl;
	struct vm_masm *m;
	uint32_t index;

	/* A stub for each exit. */
	bl = &lower->bl;
	m = &bl->masm;
	for (index = 0; index < lower->version->exit_count; index++) {
		vm_masm_bind(m, lower->outs[index]);
		vm_masm_mov_imm32(m, VM_MASM_T0, (int32_t)index);
		vm_masm_jump(m, lower->leave);
	}

	/* The leave, whose status is the step's, when some exit comes to it. */
	if (lower->version->exit_count != 0U) {
		vm_masm_bind(m, lower->leave);
		args[0].kind = VM_MASM_ARG_REG;
		args[0].reg = VM_MASM_RUN;
		args[0].value = 0;
		args[1].kind = VM_MASM_ARG_IMM;
		args[1].reg = VM_MASM_RUN;
		args[1].value = (int64_t)(uintptr_t)lower->version;
		args[2].kind = VM_MASM_ARG_REG;
		args[2].reg = VM_MASM_T0;
		args[2].value = 0;
		args[3].kind = VM_MASM_ARG_LOCAL;
		args[3].reg = VM_MASM_RUN;
		args[3].value = 0;
		vm_jit_bl_helper_plain(bl, VM_JIT_C_LEAVE, 4U, args);
		vm_masm_jump(m, bl->exit);
	}

	/* The exit, then the end of every way out. */
	vm_masm_bind(m, bl->exit);
	vm_masm_frame_drop(m, lower->plan->slot_count);
	vm_masm_epilogue(m, lower->bare);
}

/* Gives the label of an exit's stub; a number that is no exit fails the writing. */
static vm_masm_label
opt_lower_out(
	struct opt_lower *lower,
	uint32_t exit)
{
	if (exit >= lower->version->exit_count) {
		vm_masm_fail(&lower->bl.masm, EINVAL);
		return lower->leave;
	}

	/* Its stub. */
	return lower->outs[exit];
}

/* Begins one thing of at most VM_JIT_BL_INSN_MAX bytes: the island it may need comes first.  Gives its start. */
static size_t
opt_lower_open(
	struct opt_lower *lower)
{
	size_t start;

	/* The cold paths that would get out of reach are written here, jumped over. */
	vm_jit_bl_force_island(&lower->bl);
	start = vm_masm_offset(&lower->bl.masm);
	return start;
}

/* Ends a thing begun at start: one larger than the islands reckon with fails the writing. */
static void
opt_lower_close(
	struct opt_lower *lower,
	size_t start)
{
	size_t end;

	/* Its size. */
	end = vm_masm_offset(&lower->bl.masm);
	if (end - start > VM_JIT_BL_INSN_MAX)
		vm_masm_fail(&lower->bl.masm, EINVAL);
}

/* Writes the call of a typed operation's function, with its operands in T0 and T1 and its result's slot. */
static void
opt_lower_call(
	struct opt_lower *lower,
	uint32_t operation,
	uint32_t slot)
{
	struct vm_masm_arg args[3];
	uint32_t number;

	/* The operands, then the address of the slot the result goes to. */
	args[0].kind = VM_MASM_ARG_REG;
	args[0].reg = VM_MASM_T0;
	args[0].value = 0;
	args[1].kind = VM_MASM_ARG_REG;
	args[1].reg = VM_MASM_T1;
	args[1].value = 0;
	args[2].kind = VM_MASM_ARG_LOCAL;
	args[2].reg = VM_MASM_RUN;
	args[2].value = (int64_t)slot;
	number = VM_JIT_C_TYPED + (operation - (uint32_t)VM_JIT_IR_CHECK_INT32);
	vm_jit_bl_helper_plain(&lower->bl, number, 3U, args);
}

/* Gives the code and what it needs to the caller. */
static void
opt_lower_take(
	struct opt_lower *lower,
	struct vm_jit_opt_code *made)
{
	struct vm_masm *m;

	/* The code, its entry and its unwind data. */
	m = &lower->bl.masm;
	made->bytes = m->bytes;
	made->size = m->size;
	made->entry = lower->entry;
	made->unwind = lower->bl.unwind;
	m->bytes = NULL;

	/* The constant table. */
	made->consts = lower->bl.consts;
	made->const_count = lower->bl.const_count;
	lower->bl.consts = NULL;

	/* The calls to link when the code is placed. */
	made->sites = m->sites;
	made->site_count = m->site_count;
	made->far_calls = m->far_calls;
	m->sites = NULL;
	m->site_count = 0;
	m->site_capacity = 0;

	/* What the exits read, whose address the code holds. */
	made->version = lower->version;
	lower->version = NULL;
}

/* Gives back what a writing still holds. */
static void
opt_lower_release(
	struct opt_lower *lower)
{
	/* The templates' state (empty when it was never begun), the labels' tables and what the exits read. */
	vm_jit_bl_release(&lower->bl);
	free(lower->blocks);
	free(lower->edges);
	free(lower->outs);
	vm_jit_opt_free(lower->version);
}

#endif
