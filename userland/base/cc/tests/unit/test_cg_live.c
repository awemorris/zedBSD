/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of liveness.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "tests/unit/cg_fake.h"

/* Makes an empty function named f. */
static void
make_function(
	struct zc_arena *arena,
	struct cg_func *func)
{
	/* Starts an empty function. */
	zc_arena_init(arena, 0);
	cg_func_init(func, arena, "f");
}

/* Releases a function and its arena. */
static void
drop_function(
	struct zc_arena *arena,
	struct cg_func *func)
{
	/* Frees the lists, then the arena that holds the blocks. */
	cg_func_free(func);
	zc_arena_free(arena);
}

/* Appends li reg, value. */
static void
append_li(
	struct cg_block *block,
	cg_reg reg,
	int64_t value)
{
	struct cg_inst *inst;

	/* li reg, value */
	inst = cg_append(block, FAKE_LI, 2, NULL);
	inst->op[0] = cg_opd_reg(reg, 8);
	inst->op[1] = cg_opd_imm(value, 8);
}

/* Appends op dst, first, second. */
static void
append_op3(
	struct cg_block *block,
	uint32_t opcode,
	cg_reg destination,
	cg_reg first,
	cg_reg second)
{
	struct cg_inst *inst;

	/* op dst, first, second */
	inst = cg_append(block, opcode, 3, NULL);
	inst->op[0] = cg_opd_reg(destination, 8);
	inst->op[1] = cg_opd_reg(first, 8);
	inst->op[2] = cg_opd_reg(second, 8);
}

/* Appends mov destination, source. */
static void
append_mov(
	struct cg_block *block,
	cg_reg destination,
	cg_reg source)
{
	struct cg_inst *inst;

	/* mov destination, source */
	inst = cg_append(block, FAKE_MOV, 2, NULL);
	inst->op[0] = cg_opd_reg(destination, 8);
	inst->op[1] = cg_opd_reg(source, 8);
}

/* Appends out reg. */
static void
append_out(
	struct cg_block *block,
	cg_reg reg)
{
	struct cg_inst *inst;

	/* out reg */
	inst = cg_append(block, FAKE_OUT, 1, NULL);
	inst->op[0] = cg_opd_reg(reg, 8);
}

/* Appends the instructions that return: the result register is set, then ret. */
static void
append_return(
	struct cg_block *block)
{
	/* li r1, 0 ; ret */
	append_li(block, 1, 0);
	cg_append(block, FAKE_RET, 0, NULL);
}

/* Appends br target. */
static void
append_br(
	struct cg_block *block,
	uint32_t target)
{
	struct cg_inst *inst;

	/* br target */
	inst = cg_append(block, FAKE_BR, 1, NULL);
	inst->op[0] = cg_opd_block(target);
}

/* Appends cbr reg, first, second. */
static void
append_cbr(
	struct cg_block *block,
	cg_reg reg,
	uint32_t first,
	uint32_t second)
{
	struct cg_inst *inst;

	/* cbr reg, first, second */
	inst = cg_append(block, FAKE_CBR, 3, NULL);
	inst->op[0] = cg_opd_reg(reg, 8);
	inst->op[1] = cg_opd_block(first);
	inst->op[2] = cg_opd_block(second);
}

/*
 * Tells whether a set holds exactly the registers of a list that ends with
 * the no-register value: 1 or 0.
 */
static int
set_is(
	const struct cg_regset *set,
	const cg_reg *expected)
{
	size_t reg;
	size_t position;
	int wanted;
	int present;

	/* Compares the set with the list register by register, so extra registers fail too. */
	for (reg = 1;
	     reg < set->bit_count;
	     reg++) {
		wanted = 0;
		for (position = 0;
		     expected[position] != CG_REG_NONE;
		     position++) {
			if (expected[position] == reg)
				wanted = 1;
		}

		present = cg_regset_has(set, (cg_reg)reg);
		if (present != wanted)
			return 0;
	}

	/* Succeeded: the set is the list. */
	return 1;
}

/* Checks live straight. */
static void
test_live_straight(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_liveness liveness;
	struct cg_regset set;
	struct cg_regset other;
	cg_reg a;
	cg_reg b;
	cg_reg c;
	cg_reg expected[3];
	int changed;

	/* The sets: adding, removing, testing, copying, merging and comparing. */
	cg_regset_init(&set, 300);
	cg_regset_init(&other, 300);
	CHECK_U64(cg_regset_has(&set, 5), 0);
	cg_regset_add(&set, 5);
	cg_regset_add(&set, 299);
	cg_regset_add(&set, 32);
	CHECK_U64(cg_regset_has(&set, 5), 1);
	CHECK_U64(cg_regset_has(&set, 299), 1);
	CHECK_U64(cg_regset_has(&set, 32), 1);
	CHECK_U64(cg_regset_has(&set, 31), 0);
	CHECK_U64(cg_regset_has(&set, 33), 0);
	CHECK_U64(cg_regset_has(&set, 300), 0);
	CHECK_U64(cg_regset_equal(&set, &other), 0);
	cg_regset_copy(&other, &set);
	CHECK_U64(cg_regset_equal(&set, &other), 1);
	cg_regset_remove(&other, 32);
	CHECK_U64(cg_regset_has(&other, 32), 0);
	CHECK_U64(cg_regset_has(&other, 5), 1);
	CHECK_U64(cg_regset_equal(&set, &other), 0);
	changed = cg_regset_union(&other, &set);
	CHECK_U64(changed, 1);
	CHECK_U64(cg_regset_has(&other, 32), 1);
	changed = cg_regset_union(&other, &set);
	CHECK_U64(changed, 0);
	CHECK_U64(cg_regset_equal(&set, &other), 1);
	cg_regset_free(&set);
	cg_regset_free(&other);

	/* Straight code in two blocks: a and b are set in the first and used in the second, c only inside the second. */
	make_function(&arena, &func);
	a = cg_vreg_new(&func, 0);
	b = cg_vreg_new(&func, 0);
	c = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_li(block, a, 1);
	append_li(block, b, 2);
	append_br(block, 1);
	block = cg_block_new(&func);
	append_op3(block, FAKE_ADD, c, a, b);
	append_out(block, c);
	append_return(block);
	cg_func_compute_cfg(&func, &cg_fake_ops);
	cg_liveness_compute(&func, &cg_fake_ops, &liveness);
	CHECK_U64(liveness.block_count, 2);

	/* Nothing is live into the first block, a and b leave it, a and b enter the second, nothing leaves it. */
	expected[0] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_in[0], expected));
	expected[0] = a;
	expected[1] = b;
	expected[2] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_out[0], expected));
	CHECK(set_is(&liveness.live_in[1], expected));
	expected[0] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_out[1], expected));
	cg_liveness_free(&liveness);
	drop_function(&arena, &func);
}

/* Checks live branch. */
static void
test_live_branch(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_liveness liveness;
	cg_reg condition;
	cg_reg kept;
	cg_reg side;
	cg_reg expected[4];

	/* A diamond: both arms read `kept` after the join, only the second arm reads `side`. */
	make_function(&arena, &func);
	condition = cg_vreg_new(&func, 0);
	kept = cg_vreg_new(&func, 0);
	side = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_li(block, condition, 1);
	append_li(block, kept, 2);
	append_li(block, side, 3);
	append_cbr(block, condition, 1, 2);
	block = cg_block_new(&func);
	append_out(block, kept);
	append_br(block, 3);
	block = cg_block_new(&func);
	append_out(block, side);
	append_br(block, 3);
	block = cg_block_new(&func);
	append_out(block, kept);
	append_return(block);
	cg_func_compute_cfg(&func, &cg_fake_ops);
	cg_liveness_compute(&func, &cg_fake_ops, &liveness);

	/* The join needs only `kept`. */
	expected[0] = kept;
	expected[1] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_in[3], expected));
	expected[0] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_out[3], expected));

	/* The first arm passes `kept` through and ends with it; the second arm also needs `side`. */
	expected[0] = kept;
	expected[1] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_in[1], expected));
	CHECK(set_is(&liveness.live_out[1], expected));
	expected[0] = kept;
	expected[1] = side;
	expected[2] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_in[2], expected));
	expected[0] = kept;
	expected[1] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_out[2], expected));

	/* The entry block defines everything it uses, so nothing enters; what leaves is what the arms need, not the condition. */
	expected[0] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_in[0], expected));
	expected[0] = kept;
	expected[1] = side;
	expected[2] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_out[0], expected));
	cg_liveness_free(&liveness);
	drop_function(&arena, &func);
}

/* Checks live loop. */
static void
test_live_loop(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_liveness liveness;
	cg_reg count;
	cg_reg sum;
	cg_reg one;
	cg_reg expected[4];

	/* A loop: the body adds count to sum and decrements count by one; `one` is set before the loop and read in every iteration, so it crosses the back edge although nothing after the loop reads it. */
	make_function(&arena, &func);
	count = cg_vreg_new(&func, 0);
	sum = cg_vreg_new(&func, 0);
	one = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_li(block, count, 5);
	append_li(block, sum, 0);
	append_li(block, one, 1);
	append_br(block, 1);
	block = cg_block_new(&func);
	append_op3(block, FAKE_ADD, sum, sum, count);
	append_op3(block, FAKE_SUB, count, count, one);
	append_cbr(block, count, 1, 2);
	block = cg_block_new(&func);
	append_out(block, sum);
	append_return(block);
	cg_func_compute_cfg(&func, &cg_fake_ops);
	cg_liveness_compute(&func, &cg_fake_ops, &liveness);

	/* The body needs all three at its top and passes all three on, through the back edge. */
	expected[0] = count;
	expected[1] = sum;
	expected[2] = one;
	expected[3] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_in[1], expected));
	CHECK(set_is(&liveness.live_out[1], expected));
	CHECK(set_is(&liveness.live_out[0], expected));

	/* The exit needs only the sum. */
	expected[0] = sum;
	expected[1] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_in[2], expected));
	expected[0] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_out[2], expected));
	CHECK(set_is(&liveness.live_in[0], expected));
	cg_liveness_free(&liveness);
	drop_function(&arena, &func);
}

/* Checks live physical entry. */
static void
test_live_physical_entry(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_liveness liveness;
	cg_reg first;
	cg_reg second;
	cg_reg sum;
	cg_reg expected[3];

	/* A function that reads both argument registers at its entry. */
	make_function(&arena, &func);
	first = cg_vreg_new(&func, 0);
	second = cg_vreg_new(&func, 0);
	sum = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_mov(block, first, 1);
	append_mov(block, second, 2);
	append_op3(block, FAKE_ADD, sum, first, second);
	append_out(block, sum);
	append_return(block);
	cg_func_compute_cfg(&func, &cg_fake_ops);
	cg_liveness_compute(&func, &cg_fake_ops, &liveness);

	/* Only the two argument registers enter the function: the result register is set before the return reads it. */
	expected[0] = 1;
	expected[1] = 2;
	expected[2] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_in[0], expected));
	expected[0] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_out[0], expected));
	cg_liveness_free(&liveness);
	drop_function(&arena, &func);

	/* A function that does not read the second argument has only the first live at its entry. */
	make_function(&arena, &func);
	first = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_mov(block, first, 1);
	append_out(block, first);
	append_return(block);
	cg_func_compute_cfg(&func, &cg_fake_ops);
	cg_liveness_compute(&func, &cg_fake_ops, &liveness);
	expected[0] = 1;
	expected[1] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_in[0], expected));
	cg_liveness_free(&liveness);
	drop_function(&arena, &func);
}

/* Checks live call clobber. */
static void
test_live_call_clobber(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst *inst;
	struct cg_liveness liveness;
	struct cg_regset uses;
	struct cg_regset defs;
	cg_reg kept;
	cg_reg result;
	cg_reg expected[3];

	/* The call reads the two argument registers; it writes the result register and destroys the second, which counts as a write. */
	make_function(&arena, &func);
	kept = cg_vreg_new(&func, 0);
	result = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_li(block, kept, 7);
	append_li(block, 1, 1);
	append_li(block, 2, 2);
	inst = cg_append(block, FAKE_CALL, 1, NULL);
	inst->op[0] = cg_opd_sym(1, 0, CG_REF_CALL);
	append_mov(block, result, 1);
	append_op3(block, FAKE_ADD, result, result, kept);
	append_out(block, result);
	append_return(block);

	/* What the call instruction reads and writes. */
	cg_regset_init(&uses, CG_VREG_BASE + func.vreg_count);
	cg_regset_init(&defs, CG_VREG_BASE + func.vreg_count);
	cg_inst_regs(cg_inst_at(block, 3), &cg_fake_ops, &uses, &defs);
	expected[0] = 1;
	expected[1] = 2;
	expected[2] = CG_REG_NONE;
	CHECK(set_is(&uses, expected));
	CHECK(set_is(&defs, expected));
	cg_regset_free(&uses);
	cg_regset_free(&defs);

	/* The registers set before the call in the same block do not enter the block, and `kept` lives across the call without leaving the block. */
	cg_func_compute_cfg(&func, &cg_fake_ops);
	cg_liveness_compute(&func, &cg_fake_ops, &liveness);
	expected[0] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_in[0], expected));
	CHECK(set_is(&liveness.live_out[0], expected));
	cg_liveness_free(&liveness);
	drop_function(&arena, &func);

	/* Without the writes before it, the call reads both argument registers from outside the block, and the destroyed one is no longer live after it. */
	make_function(&arena, &func);
	kept = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	inst = cg_append(block, FAKE_CALL, 1, NULL);
	inst->op[0] = cg_opd_sym(1, 0, CG_REF_CALL);
	append_mov(block, kept, 1);
	append_out(block, kept);
	append_return(block);
	cg_func_compute_cfg(&func, &cg_fake_ops);
	cg_liveness_compute(&func, &cg_fake_ops, &liveness);
	expected[0] = 1;
	expected[1] = 2;
	expected[2] = CG_REG_NONE;
	CHECK(set_is(&liveness.live_in[0], expected));
	cg_liveness_free(&liveness);
	drop_function(&arena, &func);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_live_straight();
	test_live_branch();
	test_live_loop();
	test_live_physical_entry();
	test_live_call_clobber();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_cg_live");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
