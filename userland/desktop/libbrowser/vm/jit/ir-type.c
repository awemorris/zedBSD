/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The specialization of the intermediate code by the numbers' types (ir.h):
 * an instruction on numbers turns into a typed operation (typed.h), its
 * operands checked or converted before it, when its record says that only
 * numbers came; a record with anything else, or none, leaves it generic.
 *
 * The builder calls vm_jit_ir_plan and vm_jit_ir_specialize for each
 * instruction as it turns it.  A register's value stays the node it was: a
 * check of it is a node of its own, which later instructions of the same
 * block use again.
 *
 * Phis are all boxed while the blocks are made.  When all of them are there,
 * a phi whose arguments are numbers or truths of one kind is given that kind,
 * the checks on it are folded away or turned into conversions, a conditional
 * jump on a number's phi takes its truth, and the typed nodes that nothing
 * needs are taken out.  A check of a boxed value is never taken out for being
 * unused: it must leave the compiled code for a value of another kind, so that
 * the interpreter calls what the value's conversion calls.
 */

#include "vm/jit/ir.h"
#include "vm/jit/typed.h"
#include "vm/bytecode.h"

#include <errno.h>
#include <string.h>

/* The bits of a record that say what the operands were. */
#define IR_TYPE_OPERANDS	(VM_JIT_IR_SEEN_INT32 | VM_JIT_IR_SEEN_DOUBLE)

/* The bits that send an arithmetic instruction to doubles: a double came, or an answer was one. */
#define IR_TYPE_ARITHMETIC	(VM_JIT_IR_SEEN_DOUBLE | VM_JIT_IR_SEEN_RESULT_DOUBLE)

/* What an instruction on numbers becomes; the operation taken is other when the record has a bit of picks, else plain. */
struct ir_type_row {
	uint32_t opcode;	/* enum vm_opcode */
	uint32_t plain;		/* the typed operation */
	uint32_t other;		/* the typed operation, or VM_JIT_IR_NOTHING to stay generic */
	uint8_t picks;		/* bits of enum vm_jit_ir_seen */
	uint8_t wraps;		/* 1 for a bit operator, whose double operands are brought to int32 */
	uint8_t swapped;	/* 1 when the operands go the other way round */
};

/*
 * The table of the specialization.  A quotient of int32s may be no int32, so a
 * division is always a double's.  >>> may give an answer beyond int32, so it is
 * taken only from int32s that never gave one.  > and >= are < and <= with the
 * operands the other way round.
 */
static const struct ir_type_row ir_type_rows[] = {
	{ VM_OP_ADD, VM_JIT_IR_ADD_INT32, VM_JIT_IR_ADD_DOUBLE, IR_TYPE_ARITHMETIC, 0, 0 },
	{ VM_OP_INC, VM_JIT_IR_ADD_INT32, VM_JIT_IR_ADD_DOUBLE, IR_TYPE_ARITHMETIC, 0, 0 },
	{ VM_OP_SUB, VM_JIT_IR_SUB_INT32, VM_JIT_IR_SUB_DOUBLE, IR_TYPE_ARITHMETIC, 0, 0 },
	{ VM_OP_DEC, VM_JIT_IR_SUB_INT32, VM_JIT_IR_SUB_DOUBLE, IR_TYPE_ARITHMETIC, 0, 0 },
	{ VM_OP_MUL, VM_JIT_IR_MUL_INT32, VM_JIT_IR_MUL_DOUBLE, IR_TYPE_ARITHMETIC, 0, 0 },
	{ VM_OP_MOD, VM_JIT_IR_MOD_INT32, VM_JIT_IR_MOD_DOUBLE, IR_TYPE_ARITHMETIC, 0, 0 },
	{ VM_OP_NEG, VM_JIT_IR_NEG_INT32, VM_JIT_IR_NEG_DOUBLE, IR_TYPE_ARITHMETIC, 0, 0 },
	{ VM_OP_DIV, VM_JIT_IR_DIV_DOUBLE, VM_JIT_IR_DIV_DOUBLE, 0, 0, 0 },
	{ VM_OP_BIT_AND, VM_JIT_IR_AND_INT32, VM_JIT_IR_AND_INT32, 0, 1, 0 },
	{ VM_OP_BIT_OR, VM_JIT_IR_OR_INT32, VM_JIT_IR_OR_INT32, 0, 1, 0 },
	{ VM_OP_BIT_XOR, VM_JIT_IR_XOR_INT32, VM_JIT_IR_XOR_INT32, 0, 1, 0 },
	{ VM_OP_SHL, VM_JIT_IR_SHL_INT32, VM_JIT_IR_SHL_INT32, 0, 1, 0 },
	{ VM_OP_SAR, VM_JIT_IR_SAR_INT32, VM_JIT_IR_SAR_INT32, 0, 1, 0 },
	{ VM_OP_BIT_NOT, VM_JIT_IR_NOT_INT32, VM_JIT_IR_NOT_INT32, 0, 1, 0 },
	{ VM_OP_SHR, VM_JIT_IR_SHR_INT32, VM_JIT_IR_NOTHING, IR_TYPE_ARITHMETIC, 0, 0 },
	{ VM_OP_LESS, VM_JIT_IR_LT_INT32, VM_JIT_IR_LT_DOUBLE, VM_JIT_IR_SEEN_DOUBLE, 0, 0 },
	{ VM_OP_GREATER, VM_JIT_IR_LT_INT32, VM_JIT_IR_LT_DOUBLE, VM_JIT_IR_SEEN_DOUBLE, 0, 1 },
	{ VM_OP_LESS_EQ, VM_JIT_IR_LE_INT32, VM_JIT_IR_LE_DOUBLE, VM_JIT_IR_SEEN_DOUBLE, 0, 0 },
	{ VM_OP_GREATER_EQ, VM_JIT_IR_LE_INT32, VM_JIT_IR_LE_DOUBLE, VM_JIT_IR_SEEN_DOUBLE, 0, 1 },
	{ VM_OP_STRICT_EQ, VM_JIT_IR_EQ_INT32, VM_JIT_IR_EQ_DOUBLE, VM_JIT_IR_SEEN_DOUBLE, 0, 0 },
	{ VM_OP_LOOSE_EQ, VM_JIT_IR_EQ_INT32, VM_JIT_IR_EQ_DOUBLE, VM_JIT_IR_SEEN_DOUBLE, 0, 0 },
};

/* What the typing of one graph's phis works with. */
struct ir_type_phis {
	struct vm_jit_ir *graph;
	uint32_t *kinds;	/* by node: the kind a phi is found to hold, VM_JIT_REPR_NONE not yet known */
	uint8_t *boxed;		/* by node: whether a phi is kept boxed for a check that could not take its kind */
	uint32_t *phis;		/* the phis of the graph */
	uint32_t count;
};

static uint32_t ir_type_seen(const struct vm_jit_ir_types *types, uint32_t pc);
static const struct ir_type_row *ir_type_row(uint32_t opcode);
static void ir_type_reads(const struct vm_jit_ir *graph, uint32_t pc, const uint32_t *current, int *missing, int *truths);
static int ir_type_node(struct vm_jit_ir *graph, uint32_t block, uint32_t op, uint32_t pc, uint32_t state, const uint32_t *arguments,
			uint32_t count, uint32_t *node);
static int ir_type_constant(struct vm_jit_ir *graph, uint32_t block, uint32_t pc, uint32_t bits, uint32_t *node);
static int ir_type_operand(struct vm_jit_ir_typing *typing, uint32_t block, uint32_t pc, uint32_t state, uint32_t value,
			   uint32_t wanted, uint32_t *operand);
static int ir_type_wrapped(struct vm_jit_ir_typing *typing, uint32_t block, uint32_t pc, uint32_t state, uint32_t value, uint32_t *operand);
static uint32_t ir_type_checked(const struct vm_jit_ir_typing *typing, uint32_t value);
static int ir_type_check(struct vm_jit_ir_typing *typing, uint32_t block, uint32_t pc, uint32_t state, uint32_t value, uint32_t op,
			 uint32_t *check);
static int ir_type_not(struct vm_jit_ir_typing *typing, uint32_t block, uint32_t pc, uint32_t value, uint32_t *result);
static int ir_type_phis(struct ir_type_phis *phis, struct wb_arena *arena);
static void ir_type_phi_kinds(struct ir_type_phis *phis);
static int ir_type_phi_refused(struct ir_type_phis *phis);
static uint32_t ir_type_argument_kind(const struct ir_type_phis *phis, uint32_t value);
static uint32_t ir_type_join(uint32_t one, uint32_t other);
static int ir_type_phi_constants(struct ir_type_phis *phis, struct wb_arena *arena);
static int ir_type_fold(struct vm_jit_ir *graph, struct wb_arena *arena);
static void ir_type_fold_check(struct vm_jit_ir *graph, uint32_t node, uint32_t *forward);
static int ir_type_branches(struct vm_jit_ir *graph);
static int ir_type_sweep(struct vm_jit_ir *graph, struct wb_arena *arena);
static void ir_type_mark(uint8_t *used, uint32_t *stack, uint32_t *depth, uint32_t node);

/*
 * Says what the instruction at pc becomes, given the values the registers hold
 * before it: a typed operation and how its operands reach it, or nothing when
 * it stays generic.
 */
void
vm_jit_ir_plan(
	const struct vm_jit_ir_typing *typing,
	uint32_t pc,
	const uint32_t *current,
	struct vm_jit_ir_plan *plan)
{
	const struct ir_type_row *row;
	const uint32_t *words;
	uint32_t opcode;
	uint32_t seen;
	uint32_t value;
	uint32_t repr;
	int missing;
	int truths;

	/* Nothing until the record says otherwise. */
	memset(plan, 0, sizeof(*plan));
	plan->operation = VM_JIT_IR_NOTHING;
	words = typing->graph->flow->code->words;
	opcode = words[pc];

	/* A register read that has no value is for the builder to refuse. */
	ir_type_reads(typing->graph, pc, current, &missing, &truths);
	if (missing)
		return;

	/* NOT takes a record of nothing: a value held as a number or a truth is one already. */
	if (opcode == VM_OP_NOT) {
		value = current[words[pc + 2U]];
		repr = typing->graph->nodes[value].repr;
		if (repr != VM_JIT_REPR_BOXED)
			plan->operation = VM_JIT_IR_NOT_BOOL;
		return;
	}

	/* The others are specialized when their operands were numbers alone. */
	seen = ir_type_seen(typing->types, pc);
	if ((seen & VM_JIT_IR_SEEN_OTHER) != 0U || (seen & IR_TYPE_OPERANDS) == 0U)
		return;

	/* The instruction's row; one with no row stays generic. */
	row = ir_type_row(opcode);

	/* A truth is no number: an instruction on one stays generic. */
	if (row == NULL || truths)
		return;

	/* The record picks between the two operations, and a double operand of a bit operator is wrapped. */
	plan->operation = row->plain;
	if ((seen & row->picks) != 0U)
		plan->operation = row->other;
	if (row->wraps != 0U && (seen & VM_JIT_IR_SEEN_DOUBLE) != 0U)
		plan->wrap = 1;
	plan->swapped = row->swapped;
}

/*
 * Adds the nodes of a planned instruction at a block's end: the checks and
 * conversions of its operands, then its operation, all leaving to state; gives
 * the node of its result.  Returns 0, ENOMEM or E2BIG (and EINVAL only were the
 * table of checks too small, which its size rules out).
 */
int
vm_jit_ir_specialize(
	struct vm_jit_ir_typing *typing,
	uint32_t block,
	uint32_t pc,
	const uint32_t *current,
	const struct vm_jit_ir_plan *plan,
	uint32_t state,
	uint32_t *value)
{
	const struct vm_jit_typed *typed;
	const uint32_t *words;
	uint32_t arguments[2];
	uint32_t opcode;
	uint32_t source;
	uint32_t swap;
	int error;

	words = typing->graph->flow->code->words;
	opcode = words[pc];
	source = current[words[pc + 2U]];

	/* NOT has no check: its operand is held as a number or a truth already. */
	if (plan->operation == VM_JIT_IR_NOT_BOOL) {
		error = ir_type_not(typing, block, pc, source, value);
		if (error != 0)
			return error;

		/* Succeeded: the negation is made. */
		return 0;
	}

	/* The first operand, as the operation takes it. */
	typed = vm_jit_typed_op(plan->operation);
	if (plan->wrap != 0U)
		error = ir_type_wrapped(typing, block, pc, state, source, &arguments[0]);
	else
		error = ir_type_operand(typing, block, pc, state, source, typed->takes[0], &arguments[0]);
	if (error != 0)
		return error;

	/* The second: INC and DEC add and take away the int32 1. */
	if (typed->operands == 2U) {
		if (opcode == VM_OP_INC || opcode == VM_OP_DEC) {
			error = ir_type_constant(typing->graph, block, pc, 1U, &source);
			if (error != 0)
				return error;
		} else {
			source = current[words[pc + 3U]];
		}
		if (plan->wrap != 0U)
			error = ir_type_wrapped(typing, block, pc, state, source, &arguments[1]);
		else
			error = ir_type_operand(typing, block, pc, state, source, typed->takes[1], &arguments[1]);
		if (error != 0)
			return error;
	}

	/* > and >= are < and <= with the operands the other way round. */
	if (plan->swapped != 0U) {
		swap = arguments[0];
		arguments[0] = arguments[1];
		arguments[1] = swap;
	}

	/* The operation itself. */
	error = ir_type_node(typing->graph, block, plan->operation, pc, state, arguments, typed->operands, value);
	if (error != 0)
		return error;

	/* Succeeded: the instruction's nodes are made. */
	return 0;
}

/*
 * Gives the truth a conditional jump at pc takes of a value: a number's is a
 * node of its own, and a truth or a boxed value is taken as it is.  Returns 0,
 * ENOMEM or E2BIG.
 */
int
vm_jit_ir_truth(
	struct vm_jit_ir_typing *typing,
	uint32_t block,
	uint32_t pc,
	uint32_t value,
	uint32_t *truth)
{
	uint32_t repr;
	uint32_t op;
	int error;

	/* A number held as one has a truth of its own. */
	repr = typing->graph->nodes[value].repr;
	*truth = value;
	if (repr != VM_JIT_REPR_INT32 && repr != VM_JIT_REPR_DOUBLE)
		return 0;
	op = VM_JIT_IR_TRUTH_INT32;
	if (repr == VM_JIT_REPR_DOUBLE)
		op = VM_JIT_IR_TRUTH_DOUBLE;
	error = ir_type_node(typing->graph, block, op, pc, VM_JIT_IR_NONE, &value, 1U, truth);
	if (error != 0)
		return error;

	/* Succeeded: the truth is made. */
	return 0;
}

/*
 * Types a graph's phis once every block is made, folds the checks on the typed
 * ones, gives the conditional jumps on number phis their truths and takes out
 * the typed nodes that nothing needs.  The arena holds the work tables.
 * Returns 0, ENOMEM or E2BIG.
 */
int
vm_jit_ir_type_finish(
	struct vm_jit_ir *graph,
	struct wb_arena *arena)
{
	struct ir_type_phis phis;
	int error;

	/* The kinds of the phis, and their int32 constants held as int32s. */
	memset(&phis, 0, sizeof(phis));
	phis.graph = graph;
	error = ir_type_phis(&phis, arena);
	if (error != 0)
		return error;
	error = ir_type_phi_constants(&phis, arena);
	if (error != 0)
		return error;

	/* The checks the kinds make needless, and the truths the jumps now need. */
	error = ir_type_fold(graph, arena);
	if (error != 0)
		return error;
	error = ir_type_branches(graph);
	if (error != 0)
		return error;

	/* What nothing needs. */
	error = ir_type_sweep(graph, arena);
	if (error != 0)
		return error;

	/* Succeeded: the graph is typed. */
	return 0;
}

/*
 * Tells whether a node may be taken out when nothing uses it: a typed node
 * that never leaves the compiled code, or one that may only for the answer its
 * typed operands give (an overflow, a division by zero, a -0), which the
 * interpreter would compute with nothing to see.  A check of a boxed value
 * stays: a value of another kind makes the interpreter call its conversion.
 */
int
vm_jit_ir_removable(
	const struct vm_jit_ir *graph,
	uint32_t node)
{
	const struct vm_jit_ir_node *made;
	uint32_t marks;
	uint32_t index;
	uint32_t argument;

	/* A node of a boxed value, or of none, is no typed one. */
	made = &graph->nodes[node];
	if (made->repr == VM_JIT_REPR_NONE || made->repr == VM_JIT_REPR_BOXED)
		return 0;

	/* One that never leaves may go. */
	marks = vm_jit_ir_marks(made);
	if ((marks & VM_JIT_IR_EXIT) == 0U)
		return 1;

	/* One that may leave goes only when its operands are typed. */
	for (index = 0; index < made->arg_count; index++) {
		argument = graph->args[made->args + index];
		if (graph->nodes[argument].repr == VM_JIT_REPR_BOXED)
			return 0;
	}

	/* Succeeded: nothing sees its leaving. */
	return 1;
}

/*
 * Gives what an instruction's operands were: its record, or when it has none,
 * what the types assume.
 */
static uint32_t
ir_type_seen(
	const struct vm_jit_ir_types *types,
	uint32_t pc)
{
	/* A record counts, whatever it holds. */
	if (types->seen != NULL && types->seen[pc] != 0U)
		return types->seen[pc];

	/* Without one, what is assumed. */
	if (types->assume == VM_JIT_IR_ASSUME_INT32)
		return VM_JIT_IR_SEEN_INT32;
	if (types->assume == VM_JIT_IR_ASSUME_NUMBER)
		return VM_JIT_IR_SEEN_INT32 | VM_JIT_IR_SEEN_DOUBLE;

	/* Nothing is known. */
	return 0;
}

/* Gives the row of an instruction that may be typed, or NULL. */
static const struct ir_type_row *
ir_type_row(
	uint32_t opcode)
{
	uint32_t index;

	/* The table is short: one look at each. */
	for (index = 0; index < sizeof(ir_type_rows) / sizeof(ir_type_rows[0]); index++) {
		if (ir_type_rows[index].opcode == opcode)
			return &ir_type_rows[index];
	}

	/* No row: the instruction is never typed. */
	return NULL;
}

/*
 * Says whether a register operand an instruction reads has no value, and
 * whether one holds a truth.
 */
static void
ir_type_reads(
	const struct vm_jit_ir *graph,
	uint32_t pc,
	const uint32_t *current,
	int *missing,
	int *truths)
{
	const struct vm_jit_ir_opcode *info;
	const uint32_t *words;
	uint32_t operand;
	uint32_t value;

	/* Operand by operand, those read. */
	*missing = 0;
	*truths = 0;
	words = graph->flow->code->words;
	info = &vm_jit_ir_opcodes[words[pc]];
	for (operand = 1; operand <= VM_OPERANDS_MAX; operand++) {
		if ((info->reads & (1U << (operand - 1U))) == 0U)
			continue;
		value = current[words[pc + operand]];
		if (value == VM_JIT_IR_NONE)
			*missing = 1;
		else if (graph->nodes[value].repr == VM_JIT_REPR_BOOL)
			*truths = 1;
	}
}

/*
 * Adds a typed operation's node at a block's end, of the instruction at pc; it
 * takes state when it may leave.
 */
static int
ir_type_node(
	struct vm_jit_ir *graph,
	uint32_t block,
	uint32_t op,
	uint32_t pc,
	uint32_t state,
	const uint32_t *arguments,
	uint32_t count,
	uint32_t *node)
{
	const struct vm_jit_typed *typed;
	struct vm_jit_ir_node *made;
	uint32_t index;
	int error;

	/* The node and its arguments. */
	error = vm_jit_ir_add_node(graph, block, op, count, node);
	if (error != 0)
		return error;
	typed = vm_jit_typed_op(op);
	made = &graph->nodes[*node];
	made->repr = typed->gives;
	made->pc = pc;
	made->opcode = graph->flow->code->words[pc];
	if (typed->leaves != 0U)
		made->state = state;
	for (index = 0; index < count; index++)
		graph->args[made->args + index] = arguments[index];

	/* Succeeded: the node is added. */
	return 0;
}

/* Adds an int32 constant held as an int32, for the instruction at pc. */
static int
ir_type_constant(
	struct vm_jit_ir *graph,
	uint32_t block,
	uint32_t pc,
	uint32_t bits,
	uint32_t *node)
{
	struct vm_jit_ir_node *made;
	int error;

	/* The node, of no instruction of its own. */
	error = vm_jit_ir_add_node(graph, block, VM_JIT_IR_INT, 0, node);
	if (error != 0)
		return error;
	made = &graph->nodes[*node];
	made->repr = VM_JIT_REPR_INT32;
	made->aux = bits;
	made->pc = pc;

	/* Succeeded: the constant is added. */
	return 0;
}

/*
 * Gives a value as an operand of the kind wanted (int32 or double): a boxed
 * one is checked once in the block, an int32 constant is taken as one, and one
 * held as the other kind of number is converted.
 */
static int
ir_type_operand(
	struct vm_jit_ir_typing *typing,
	uint32_t block,
	uint32_t pc,
	uint32_t state,
	uint32_t value,
	uint32_t wanted,
	uint32_t *operand)
{
	struct vm_jit_ir *graph;
	uint32_t check;
	uint32_t op;
	uint32_t repr;
	int error;

	graph = typing->graph;
	if (graph->nodes[value].op == VM_JIT_IR_INT && graph->nodes[value].repr == VM_JIT_REPR_BOXED) {
		/* An int32 the unit gives needs no check. */
		error = ir_type_constant(graph, block, pc, graph->nodes[value].aux, &value);
		if (error != 0)
			return error;
	} else if (graph->nodes[value].repr == VM_JIT_REPR_BOXED) {
		/* A boxed value is checked, unless the block checked it before. */
		check = ir_type_checked(typing, value);
		if (check == VM_JIT_IR_NONE) {
			op = VM_JIT_IR_CHECK_INT32;
			if (wanted == VM_JIT_REPR_DOUBLE)
				op = VM_JIT_IR_CHECK_NUMBER;
			error = ir_type_check(typing, block, pc, state, value, op, &check);
			if (error != 0)
				return error;
		}
		value = check;
	}

	/* The kind wanted, converted when it is the other. */
	repr = graph->nodes[value].repr;
	*operand = value;
	if (repr == wanted)
		return 0;
	op = VM_JIT_IR_INT32_TO_DOUBLE;
	if (wanted == VM_JIT_REPR_INT32)
		op = VM_JIT_IR_DOUBLE_TO_INT32;
	error = ir_type_node(graph, block, op, pc, state, &value, 1U, operand);
	if (error != 0)
		return error;

	/* Succeeded: the operand is made. */
	return 0;
}

/*
 * Gives a bit operator's operand as an int32: a number that is held or checked
 * as a double is brought to int32 as ECMAScript's ToInt32 does.
 */
static int
ir_type_wrapped(
	struct vm_jit_ir_typing *typing,
	uint32_t block,
	uint32_t pc,
	uint32_t state,
	uint32_t value,
	uint32_t *operand)
{
	struct vm_jit_ir *graph;
	uint32_t check;
	uint32_t repr;
	uint32_t number;
	int error;

	/* What it is held as, or was checked as before. */
	graph = typing->graph;
	repr = graph->nodes[value].repr;
	check = VM_JIT_IR_NONE;
	if (repr == VM_JIT_REPR_BOXED)
		check = ir_type_checked(typing, value);

	/* An int32 is its own. */
	if (repr == VM_JIT_REPR_INT32 ||
	    graph->nodes[value].op == VM_JIT_IR_INT ||
	    (check != VM_JIT_IR_NONE &&
	     graph->nodes[check].repr == VM_JIT_REPR_INT32)) {
		error = ir_type_operand(typing, block, pc, state, value, VM_JIT_REPR_INT32, operand);
		if (error != 0)
			return error;

		/* Succeeded: the int32 is made. */
		return 0;
	}

	/* A double is wrapped. */
	error = ir_type_operand(typing, block, pc, state, value, VM_JIT_REPR_DOUBLE, &number);
	if (error != 0)
		return error;
	error = ir_type_node(graph, block, VM_JIT_IR_WRAP_INT32, pc, state, &number, 1U, operand);
	if (error != 0)
		return error;

	/* Succeeded: the int32 is made. */
	return 0;
}

/* Gives the check a block made of a value, or NONE. */
static uint32_t
ir_type_checked(
	const struct vm_jit_ir_typing *typing,
	uint32_t value)
{
	uint32_t index;

	/* A block checks few values: one look at each. */
	for (index = 0; index < typing->checked_count; index++) {
		if (typing->checked[index].value == value)
			return typing->checked[index].check;
	}

	/* Not checked yet. */
	return VM_JIT_IR_NONE;
}

/*
 * Adds a check of a boxed value and remembers it for the rest of the block.
 * Returns 0, ENOMEM, E2BIG, or EINVAL when the table of checks is full, which
 * its size rules out.
 */
static int
ir_type_check(
	struct vm_jit_ir_typing *typing,
	uint32_t block,
	uint32_t pc,
	uint32_t state,
	uint32_t value,
	uint32_t op,
	uint32_t *check)
{
	struct vm_jit_ir_checked *kept;
	int error;

	/* The node. */
	error = ir_type_node(typing->graph, block, op, pc, state, &value, 1U, check);
	if (error != 0)
		return error;
	typing->graph->checks_made++;

	/* Kept; the table has room for every check a block's instructions can make. */
	if (typing->checked_count >= typing->checked_room)
		return EINVAL;
	kept = &typing->checked[typing->checked_count];
	kept->value = value;
	kept->check = *check;
	typing->checked_count++;

	/* Succeeded: the check is added. */
	return 0;
}

/* Adds NOT of a value held as a number or a truth. */
static int
ir_type_not(
	struct vm_jit_ir_typing *typing,
	uint32_t block,
	uint32_t pc,
	uint32_t value,
	uint32_t *result)
{
	uint32_t truth;
	int error;

	/* A number's truth first. */
	error = vm_jit_ir_truth(typing, block, pc, value, &truth);
	if (error != 0)
		return error;
	error = ir_type_node(typing->graph, block, VM_JIT_IR_NOT_BOOL, pc, VM_JIT_IR_NONE, &truth, 1U, result);
	if (error != 0)
		return error;

	/* Succeeded: the negation is made. */
	return 0;
}

/*
 * Finds the kind each phi holds and writes it: the join of its arguments'
 * kinds, a phi's own being found along with the others.  A phi whose kind a
 * check on it cannot take stays boxed, which the others then see.
 */
static int
ir_type_phis(
	struct ir_type_phis *phis,
	struct wb_arena *arena)
{
	struct vm_jit_ir *graph;
	uint32_t node;
	uint32_t index;
	size_t count;
	int refused;

	/* The work tables, one place a node. */
	graph = phis->graph;
	count = (size_t)graph->node_count + 1U;
	phis->kinds = wb_arena_alloc(arena, count * sizeof(*phis->kinds));
	if (phis->kinds == NULL)
		return ENOMEM;
	phis->boxed = wb_arena_alloc(arena, count);
	if (phis->boxed == NULL)
		return ENOMEM;
	phis->phis = wb_arena_alloc(arena, count * sizeof(*phis->phis));
	if (phis->phis == NULL)
		return ENOMEM;
	memset(phis->boxed, 0, count);

	/* The phis there are. */
	for (node = 0; node < graph->node_count; node++) {
		phis->kinds[node] = VM_JIT_REPR_NONE;
		if (graph->nodes[node].op == VM_JIT_IR_PHI && graph->nodes[node].block != VM_JIT_IR_NONE) {
			phis->phis[phis->count] = node;
			phis->count++;
		}
	}

	/* Their kinds, again while a check refuses one. */
	refused = 1;
	while (refused != 0) {
		ir_type_phi_kinds(phis);
		refused = ir_type_phi_refused(phis);
	}

	/* Each phi holds its kind; one that no value reaches stays boxed. */
	for (index = 0; index < phis->count; index++) {
		node = phis->phis[index];
		if (phis->kinds[node] == VM_JIT_REPR_NONE)
			phis->kinds[node] = VM_JIT_REPR_BOXED;
		graph->nodes[node].repr = (uint8_t)phis->kinds[node];
	}

	/* Succeeded: the phis are typed. */
	return 0;
}

/*
 * Fills the phis' kinds from nothing known: each is the join of its
 * arguments' kinds, passes repeating while one grows.
 */
static void
ir_type_phi_kinds(
	struct ir_type_phis *phis)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	uint32_t index;
	uint32_t edge;
	uint32_t node;
	uint32_t kind;
	uint32_t argument;
	int changed;

	/* Nothing known, but what stays boxed. */
	graph = phis->graph;
	for (index = 0; index < phis->count; index++) {
		node = phis->phis[index];
		phis->kinds[node] = VM_JIT_REPR_NONE;
		if (phis->boxed[node] != 0U)
			phis->kinds[node] = VM_JIT_REPR_BOXED;
	}

	/* Passes while a kind grows. */
	changed = 1;
	while (changed != 0) {
		changed = 0;
		for (index = 0; index < phis->count; index++) {
			node = phis->phis[index];
			if (phis->boxed[node] != 0U)
				continue;
			made = &graph->nodes[node];
			kind = VM_JIT_REPR_NONE;

			/* The join of what each edge brings. */
			for (edge = 0; edge < made->arg_count; edge++) {
				argument = ir_type_argument_kind(phis, graph->args[made->args + edge]);
				kind = ir_type_join(kind, argument);
			}

			if (kind != phis->kinds[node]) {
				phis->kinds[node] = kind;
				changed = 1;
			}
		}
	}
}

/*
 * Keeps boxed the phis of a kind that a check on them cannot turn into what it
 * gives: a truth for a number's check, or a number for a truth's.  Tells
 * whether one more was.
 */
static int
ir_type_phi_refused(
	struct ir_type_phis *phis)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	const struct vm_jit_typed *typed;
	uint32_t node;
	uint32_t argument;
	uint32_t kind;
	int truth;
	int number;
	int refused;

	/* Every check there is. */
	graph = phis->graph;
	refused = 0;
	for (node = 0; node < graph->node_count; node++) {
		made = &graph->nodes[node];
		typed = vm_jit_typed_op(made->op);
		if (typed == NULL ||
		    made->block == VM_JIT_IR_NONE ||
		    typed->takes[0] != VM_JIT_REPR_BOXED)
			continue;
		argument = graph->args[made->args];
		if (graph->nodes[argument].op != VM_JIT_IR_PHI || phis->boxed[argument] != 0U)
			continue;

		/* A truth and a number do not turn into each other. */
		kind = phis->kinds[argument];
		truth = 0;
		if (kind == VM_JIT_REPR_BOOL)
			truth = 1;
		number = 0;
		if (kind == VM_JIT_REPR_INT32 || kind == VM_JIT_REPR_DOUBLE)
			number = 1;
		if ((typed->gives == VM_JIT_REPR_BOOL && number) || (typed->gives != VM_JIT_REPR_BOOL && truth)) {
			phis->boxed[argument] = 1;
			refused = 1;
		}
	}

	/* Gives whether another phi stays boxed. */
	return refused;
}

/* Gives the kind of value a phi's argument brings. */
static uint32_t
ir_type_argument_kind(
	const struct ir_type_phis *phis,
	uint32_t value)
{
	const struct vm_jit_ir_node *made;

	made = &phis->graph->nodes[value];
	if (made->op == VM_JIT_IR_PHI)
		return phis->kinds[value];
	if (made->op == VM_JIT_IR_INT)
		return VM_JIT_REPR_INT32;

	/* Another node's value is held as it says. */
	return made->repr;
}

/* Gives the kind that holds the values of two kinds; NONE holds no value. */
static uint32_t
ir_type_join(
	uint32_t one,
	uint32_t other)
{
	/* No value yet on one side: the other's kind holds them all. */
	if (one == VM_JIT_REPR_NONE)
		return other;
	if (other == VM_JIT_REPR_NONE)
		return one;

	/* The same kind on both. */
	if (one == other)
		return one;

	/* A double holds every int32. */
	if ((one == VM_JIT_REPR_INT32 && other == VM_JIT_REPR_DOUBLE) ||
	    (one == VM_JIT_REPR_DOUBLE && other == VM_JIT_REPR_INT32))
		return VM_JIT_REPR_DOUBLE;

	/* Anything else is held boxed. */
	return VM_JIT_REPR_BOXED;
}

/*
 * Gives each number phi whose argument is a boxed int32 constant an int32
 * constant of its own, placed just after that one, whose value holds wherever
 * the first did.
 */
static int
ir_type_phi_constants(
	struct ir_type_phis *phis,
	struct wb_arena *arena)
{
	struct vm_jit_ir *graph;
	uint32_t *copies;
	uint32_t index;
	uint32_t edge;
	uint32_t node;
	uint32_t argument;
	uint32_t copy;
	uint32_t bits;
	uint32_t pc;
	uint32_t before;
	uint32_t kind;
	uint32_t node_count;
	int error;

	/* A constant's copy, made once. */
	graph = phis->graph;
	node_count = graph->node_count;
	copies = wb_arena_alloc(arena, ((size_t)node_count + 1U) * sizeof(*copies));
	if (copies == NULL)
		return ENOMEM;
	for (node = 0; node < node_count; node++)
		copies[node] = VM_JIT_IR_NONE;

	/* Each number phi's arguments. */
	for (index = 0; index < phis->count; index++) {
		node = phis->phis[index];
		kind = graph->nodes[node].repr;
		if (kind != VM_JIT_REPR_INT32 && kind != VM_JIT_REPR_DOUBLE)
			continue;
		for (edge = 0; edge < graph->nodes[node].arg_count; edge++) {
			argument = graph->args[graph->nodes[node].args + edge];
			if (graph->nodes[argument].op != VM_JIT_IR_INT || graph->nodes[argument].repr != VM_JIT_REPR_BOXED)
				continue;

			/* The first time, its copy is made. */
			copy = copies[argument];
			if (copy == VM_JIT_IR_NONE) {
				bits = graph->nodes[argument].aux;
				pc = graph->nodes[argument].pc;
				before = graph->nodes[argument].next;
				error = ir_type_constant(graph, graph->nodes[argument].block, pc, bits, &copy);
				if (error != 0)
					return error;
				graph->nodes[copy].opcode = graph->nodes[argument].opcode;
				vm_jit_ir_move_before(graph, copy, before);
				copies[argument] = copy;
			}

			graph->args[graph->nodes[node].args + edge] = copy;
		}
	}

	/* Succeeded: the constants are held as int32s. */
	return 0;
}

/* Folds the checks on typed phis, and writes what stays wherever the folded ones were used. */
static int
ir_type_fold(
	struct vm_jit_ir *graph,
	struct wb_arena *arena)
{
	const struct vm_jit_typed *typed;
	uint32_t *forward;
	uint32_t node;
	uint32_t index;
	uint32_t node_count;

	/* Every value stands for itself at first. */
	node_count = graph->node_count;
	forward = wb_arena_alloc(arena, ((size_t)node_count + 1U) * sizeof(*forward));
	if (forward == NULL)
		return ENOMEM;
	for (node = 0; node < node_count; node++)
		forward[node] = node;

	/* The checks. */
	for (node = 0; node < node_count; node++) {
		typed = vm_jit_typed_op(graph->nodes[node].op);
		if (typed == NULL ||
		    graph->nodes[node].block == VM_JIT_IR_NONE ||
		    typed->takes[0] != VM_JIT_REPR_BOXED)
			continue;
		ir_type_fold_check(graph, node, forward);
	}

	/*
	 * A check folded into its phi is read through.  The builder puts no check
	 * into a register, so no state or block's end holds one now; one that a
	 * later pass puts there is read through too.
	 */
	for (index = 0; index < graph->arg_count; index++) {
		if (graph->args[index] < node_count)
			graph->args[index] = forward[graph->args[index]];
	}
	for (index = 0; index < graph->entry_count; index++) {
		if (graph->entries[index].value < node_count)
			graph->entries[index].value = forward[graph->entries[index].value];
	}

	/* Succeeded: the checks are folded. */
	return 0;
}

/*
 * Folds one check whose value is a typed phi: the phi itself when it holds
 * what the check gives, else the conversion, which may leave when it turns a
 * double into an int32 and then keeps the check's state.
 */
static void
ir_type_fold_check(
	struct vm_jit_ir *graph,
	uint32_t node,
	uint32_t *forward)
{
	const struct vm_jit_typed *typed;
	struct vm_jit_ir_node *made;
	uint32_t argument;
	uint32_t kind;

	/* Only a check of a phi the typing gave a kind. */
	made = &graph->nodes[node];
	argument = graph->args[made->args];
	kind = graph->nodes[argument].repr;
	if (graph->nodes[argument].op != VM_JIT_IR_PHI || kind == VM_JIT_REPR_BOXED)
		return;

	/* The phi's own kind, or the conversion from it. */
	typed = vm_jit_typed_op(made->op);
	if (kind == typed->gives) {
		forward[node] = argument;
		vm_jit_ir_unlink(graph, node);
	} else if (typed->gives == VM_JIT_REPR_DOUBLE) {
		made->op = VM_JIT_IR_INT32_TO_DOUBLE;
		made->state = VM_JIT_IR_NONE;
	} else {
		made->op = VM_JIT_IR_DOUBLE_TO_INT32;
	}
	graph->checks_folded++;
}

/* Gives each conditional jump on a number's phi the truth of the phi. */
static int
ir_type_branches(
	struct vm_jit_ir *graph)
{
	struct vm_jit_ir_typing typing;
	uint32_t node_count;
	uint32_t node;
	uint32_t block;
	uint32_t pc;
	uint32_t value;
	uint32_t truth;
	int error;

	/* The jumps there are before any truth is added. */
	memset(&typing, 0, sizeof(typing));
	typing.graph = graph;
	node_count = graph->node_count;
	for (node = 0; node < node_count; node++) {
		if (graph->nodes[node].op != VM_JIT_IR_BRANCH || graph->nodes[node].block == VM_JIT_IR_NONE)
			continue;
		value = graph->args[graph->nodes[node].args];
		block = graph->nodes[node].block;
		pc = graph->nodes[node].pc;
		error = vm_jit_ir_truth(&typing, block, pc, value, &truth);
		if (error != 0)
			return error;
		if (truth == value)
			continue;

		/* The truth stands before the jump, which takes it. */
		vm_jit_ir_move_before(graph, truth, node);
		graph->args[graph->nodes[node].args] = truth;
	}

	/* Succeeded: the jumps have their truths. */
	return 0;
}

/*
 * Takes out the typed nodes that nothing needs: those a block's end, a node
 * that stays or such a node's state reaches are kept.
 */
static int
ir_type_sweep(
	struct vm_jit_ir *graph,
	struct wb_arena *arena)
{
	const struct vm_jit_ir_node *made;
	const struct vm_jit_ir_state *state;
	const struct vm_jit_ir_block *block;
	uint8_t *used;
	uint32_t *stack;
	uint32_t depth;
	uint32_t node;
	uint32_t index;
	uint32_t id;
	size_t count;
	int removable;

	/* The marks and the nodes still to look at. */
	count = (size_t)graph->node_count + 1U;
	used = wb_arena_alloc(arena, count);
	if (used == NULL)
		return ENOMEM;
	stack = wb_arena_alloc(arena, count * sizeof(*stack));
	if (stack == NULL)
		return ENOMEM;
	memset(used, 0, count);
	depth = 0;

	/* What stays for its own sake, and what the blocks' ends keep. */
	for (id = 0; id < graph->block_count; id++) {
		block = &graph->blocks[id];
		for (node = block->first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
			removable = vm_jit_ir_removable(graph, node);
			if (!removable)
				ir_type_mark(used, stack, &depth, node);
		}
		for (index = 0; index < block->out_count; index++)
			ir_type_mark(used, stack, &depth, graph->entries[block->outs + index].value);
	}

	/* Each kept node keeps its arguments and its state's values. */
	while (depth > 0U) {
		depth--;
		made = &graph->nodes[stack[depth]];
		for (index = 0; index < made->arg_count; index++)
			ir_type_mark(used, stack, &depth, graph->args[made->args + index]);
		if (made->state == VM_JIT_IR_NONE)
			continue;
		state = &graph->states[made->state];
		for (index = 0; index < state->count; index++)
			ir_type_mark(used, stack, &depth, graph->entries[state->first + index].value);
	}

	/* The rest go. */
	for (node = 0; node < graph->node_count; node++) {
		if (graph->nodes[node].block != VM_JIT_IR_NONE && used[node] == 0U)
			vm_jit_ir_unlink(graph, node);
	}

	/* Succeeded: nothing unused stays typed. */
	return 0;
}

/* Marks a node as used, and keeps it to be looked at, the first time. */
static void
ir_type_mark(
	uint8_t *used,
	uint32_t *stack,
	uint32_t *depth,
	uint32_t node)
{
	if (used[node] != 0U)
		return;
	used[node] = 1;
	stack[*depth] = node;
	(*depth)++;
}
