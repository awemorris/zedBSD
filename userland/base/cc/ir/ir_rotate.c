/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Copying the test of a loop to where the loop goes round.
 *
 *     H: test; cbr c, body, exit            H: test; cbr c, body, exit
 *     body: ...                      -->    body: ...
 *     L: ...; br H                          L: ...; test'; cbr c', body, exit
 *
 * H is then run only on the way into the loop, and a round takes one
 * conditional branch.  The IR is not in SSA form, so the instructions of the
 * test are copied as they are: there are no phi nodes, and no value that
 * crosses blocks has to be renamed.
 *
 * - A branch is a loop's way back when a depth first walk from the entry
 *   finds it going to a block on its own path.  The numbers of the blocks do
 *   not tell, since a for statement numbers its body below its test.
 * - A way back ends in a plain branch and its target H in a conditional one,
 *   so no block is both; the table of the pairs is made before any block is
 *   changed, since a block that received a copy would look like a test.
 * - Only a test of at most LOOP_TEST_LIMIT instructions is copied, made of
 *   pure computations, loads, constants and copies.  A volatile load keeps
 *   its count, since the load still runs once a round.  A store, a call, an
 *   atomic, an assembly statement and the address of a slot or a symbol are
 *   not copied.
 * - One test is copied at most LOOP_TEST_COPIES times; the other ways back
 *   still branch to H.
 * - A register written once in the function and read only after that in H
 *   gets a new number in the copy, so that the back end still sees a
 *   comparison with one use beside its branch.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "lib/zc.h"
#include "ir/ir.h"

/* The most instructions, with the branch that ends it, of a test that is copied. */
#define LOOP_TEST_LIMIT 8U

/* The most copies of one test. */
#define LOOP_TEST_COPIES 2U

/*
 * Where the walk that finds the ways back of the loops stands with a block:
 * not reached yet, on the path from the entry to the block it looks at, or
 * finished with all its successors.
 */
enum walk_color {
	WALK_UNSEEN = 0,
	WALK_ON_PATH,
	WALK_DONE
};

static void find_back_branches(const struct ir_func *func, uint32_t *header_of);
static unsigned successor_count(const struct ir_inst *terminator);
static uint32_t successor_at(const struct ir_inst *terminator, unsigned index);
static void count_registers(const struct ir_func *func, uint32_t *definitions, uint32_t *uses);
static int test_can_be_copied(const struct ir_block *header);
static void copy_test(struct ir_func *func, struct ir_block *latch, const struct ir_block *header, const uint32_t *definitions, const uint32_t *uses);
static uint32_t count_later_uses(const struct ir_block *header, uint32_t index, ir_vreg vreg);

/*
 * Copies the test of each loop to the end of the loop and returns the number
 * of copies made.
 *
 * Only runs when func->passes includes IR_PASS_LOOP_TEST.
 */
unsigned
ir_copy_loop_tests(
	struct ir_func *func)
{
	const struct ir_block *header_block;
	struct ir_block *latch;
	uint32_t *header_of;
	uint32_t *definitions;
	uint32_t *uses;
	unsigned char *copies;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t header;
	unsigned copied;
	int can_copy;

	/* Skips functions that do not enable this pass. */
	if ((func->passes & IR_PASS_LOOP_TEST) == 0)
		return 0;

	/* A function that calls one that returns twice keeps the shape the front end gave it. */
	if (func->calls_returns_twice != 0)
		return 0;

	block_count = ir_block_count(func);
	if (block_count == 0)
		return 0;

	/* Finds every way back before changing anything. */
	header_of = zc_xcalloc((size_t)block_count, sizeof(*header_of));
	find_back_branches(func, header_of);

	/* Counts the writes and the reads of every register before any copy adds to them. */
	definitions = zc_xcalloc((size_t)func->vreg_count + 1, sizeof(*definitions));
	uses = zc_xcalloc((size_t)func->vreg_count + 1, sizeof(*uses));
	count_registers(func, definitions, uses);

	/* Copies each test into the ways back to it, from the highest block number down. */
	copies = zc_xcalloc((size_t)block_count, sizeof(*copies));
	copied = 0;
	for (block_number = block_count;
	     block_number > 0;
	     block_number--) {
		header = header_of[block_number - 1];
		if (header == IR_NONE)
			continue;

		if (copies[header] >= LOOP_TEST_COPIES)
			continue;

		/* Leaves a test that cannot be copied where it is. */
		header_block = ir_block_at(func, header);
		can_copy = test_can_be_copied(header_block);
		if (can_copy == 0)
			continue;

		latch = ir_block_at(func, block_number - 1);
		copy_test(func, latch, header_block, definitions, uses);
		copies[header]++;
		copied++;
	}

	/* Releases the tables of the pass. */
	free(header_of);
	free(definitions);
	free(uses);
	free(copies);

	/* Succeeded: reports the number of copies made. */
	return copied;
}

/* Puts in header_of the block of the test each plain branch goes back to, or IR_NONE. */
static void
find_back_branches(
	const struct ir_func *func,
	uint32_t *header_of)
{
	const struct ir_inst *terminator;
	const struct ir_inst *target_end;
	uint32_t *stack;
	unsigned *next_successor;
	unsigned char *color;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t target;
	unsigned successors;
	size_t depth;

	/* No block is a way back until the walk says so. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		header_of[block_number] = IR_NONE;

	/* Walks from the entry, depth first, with a stack of its own. */
	color = zc_xcalloc((size_t)block_count, sizeof(*color));
	next_successor = zc_xcalloc((size_t)block_count, sizeof(*next_successor));
	stack = zc_xcalloc((size_t)block_count, sizeof(*stack));
	stack[0] = 0;
	depth = 1;
	color[0] = WALK_ON_PATH;
	while (depth > 0) {
		block_number = stack[depth - 1];
		terminator = ir_block_terminator(ir_block_at(func, block_number));
		successors = successor_count(terminator);

		/* Every successor was looked at: the block leaves the path. */
		if (next_successor[block_number] >= successors) {
			color[block_number] = WALK_DONE;
			depth--;
			continue;
		}

		target = successor_at(terminator, next_successor[block_number]);
		next_successor[block_number]++;

		/* A new block joins the path. */
		if (color[target] == WALK_UNSEEN) {
			color[target] = WALK_ON_PATH;
			stack[depth] = target;
			depth++;
			continue;
		}

		/* Only an edge to a block on the path closes a loop. */
		if (color[target] != WALK_ON_PATH)
			continue;

		/* A test can be copied where a plain branch goes back to a conditional one. */
		if (terminator->op != IR_BR)
			continue;

		target_end = ir_block_terminator(ir_block_at(func, target));
		if (target_end->op == IR_CBR)
			header_of[block_number] = target;
	}

	/* Releases the tables of the walk. */
	free(color);
	free(next_successor);
	free(stack);
}

/* Returns how many blocks a terminator can jump to. */
static unsigned
successor_count(
	const struct ir_inst *terminator)
{
	/* Each terminator names its blocks in its own way. */
	switch (terminator->op) {
	case IR_BR:
		return 1;

	case IR_CBR:
		return 2;

	case IR_SWITCH:
		return terminator->switch_table->case_count + 1;

	default:
		break;
	}

	/* A return or an unreachable marker leaves the function. */
	return 0;
}

/* Returns the index-th block a terminator can jump to. */
static uint32_t
successor_at(
	const struct ir_inst *terminator,
	unsigned index)
{
	/* A branch has its block in a[0], a conditional branch in a[1] and a[2]. */
	if (terminator->op == IR_BR)
		return terminator->a[0].u.block;

	if (terminator->op == IR_CBR)
		return terminator->a[1 + index].u.block;

	/* A switch has its cases, then its default. */
	if (index < terminator->switch_table->case_count)
		return terminator->switch_table->cases[index].block;

	return terminator->switch_table->default_block;
}

/* Counts, for every register, the instructions and parameters that write it and the operands that read it. */
static void
count_registers(
	const struct ir_func *func,
	uint32_t *definitions,
	uint32_t *uses)
{
	const struct ir_block *block;
	const struct ir_param *param;
	const struct ir_operand *operand;
	struct ir_inst *inst;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t index;
	uint32_t count;
	uint32_t param_number;
	unsigned operand_count;
	unsigned operand_number;

	/* A parameter is written on entry. */
	for (param_number = 0;
	     param_number < func->params.count;
	     param_number++) {
		param = ir_param_at(func, param_number);
		if (param->vreg != 0)
			definitions[param->vreg]++;
	}

	/* Goes through every instruction of every block. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		count = ir_inst_count(block);
		for (index = 0;
		     index < count;
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->result != 0)
				definitions[inst->result]++;

			/* Counts each register the instruction reads. */
			operand_count = ir_inst_operand_count(inst);
			for (operand_number = 0;
			     operand_number < operand_count;
			     operand_number++) {
				operand = ir_inst_operand_at(inst, operand_number);
				if (operand->kind == IR_OPD_VREG)
					uses[operand->u.vreg]++;
			}
		}
	}
}

/* Tells whether a test is short and made only of instructions that may be written twice. */
static int
test_can_be_copied(
	const struct ir_block *header)
{
	const struct ir_inst *inst;
	uint32_t index;
	uint32_t count;
	int pure;

	count = ir_inst_count(header);
	if (count > LOOP_TEST_LIMIT)
		return 0;

	/* Looks at every instruction before the branch that ends the block. */
	for (index = 0;
	     index + 1 < count;
	     index++) {
		inst = ir_inst_at(header, index);
		pure = ir_inst_is_pure(inst);
		if (pure != 0)
			continue;

		/* A load, a constant and a copy are as harmless to write twice. */
		if (inst->op == IR_LOAD ||
		    inst->op == IR_CONST ||
		    inst->op == IR_COPY)
			continue;

		return 0;
	}

	/* Succeeded: the whole test may be copied. */
	return 1;
}

/*
 * Puts the instructions of a test in place of the plain branch that ends
 * latch, giving new numbers to the registers that live only within the test.
 */
static void
copy_test(
	struct ir_func *func,
	struct ir_block *latch,
	const struct ir_block *header,
	const uint32_t *definitions,
	const uint32_t *uses)
{
	ir_vreg old_numbers[LOOP_TEST_LIMIT];
	ir_vreg new_numbers[LOOP_TEST_LIMIT];
	struct ir_operand *operand;
	struct ir_inst *copy;
	enum ir_type type;
	ir_vreg fresh;
	uint32_t index;
	uint32_t count;
	uint32_t later_uses;
	unsigned renamed;
	unsigned operand_count;
	unsigned operand_number;
	unsigned number;

	/* The plain branch to the test goes; the test and its conditional branch take its place. */
	zc_vec_truncate(&latch->insts, latch->insts.count - 1);

	/* Appends the instructions of the test one by one. */
	renamed = 0;
	count = ir_inst_count(header);
	for (index = 0;
	     index < count;
	     index++) {
		copy = zc_vec_push(&latch->insts);
		*copy = *ir_inst_at(header, index);

		/* Reads the new numbers of the registers renamed before this instruction; no copied instruction shares a description with the original. */
		operand_count = ir_inst_operand_count(copy);
		for (operand_number = 0;
		     operand_number < operand_count;
		     operand_number++) {
			operand = ir_inst_operand_at(copy, operand_number);
			if (operand->kind != IR_OPD_VREG)
				continue;

			/* Finds the register among the renamed ones. */
			for (number = 0;
			     number < renamed;
			     number++) {
				if (operand->u.vreg == old_numbers[number]) {
					operand->u.vreg = new_numbers[number];
					break;
				}
			}
		}

		if (copy->result == 0)
			continue;

		/* A register another instruction writes, or that is read outside the rest of the test, keeps its number. */
		if (definitions[copy->result] != 1)
			continue;

		later_uses = count_later_uses(header, index, copy->result);
		if (later_uses != uses[copy->result])
			continue;

		/* Gives the copy a register of its own, so that each comparison has one use. */
		type = ir_vreg_type(func, copy->result);
		fresh = ir_vreg_new(func, type);
		old_numbers[renamed] = copy->result;
		new_numbers[renamed] = fresh;
		renamed++;
		copy->result = fresh;
	}
}

/* Returns how many operands of the instructions of a test after the one at index read a register. */
static uint32_t
count_later_uses(
	const struct ir_block *header,
	uint32_t index,
	ir_vreg vreg)
{
	const struct ir_operand *operand;
	struct ir_inst *inst;
	uint32_t later;
	uint32_t count;
	uint32_t found;
	unsigned operand_count;
	unsigned operand_number;

	/* Goes through the instructions that follow. */
	found = 0;
	count = ir_inst_count(header);
	for (later = index + 1;
	     later < count;
	     later++) {
		inst = ir_inst_at(header, later);
		operand_count = ir_inst_operand_count(inst);
		for (operand_number = 0;
		     operand_number < operand_count;
		     operand_number++) {
			operand = ir_inst_operand_at(inst, operand_number);
			if (operand->kind == IR_OPD_VREG && operand->u.vreg == vreg)
				found++;
		}
	}

	/* Reports the reads found. */
	return found;
}
