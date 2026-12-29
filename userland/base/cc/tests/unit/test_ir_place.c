/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of basic block placement and loop-test rotation.
 *
 * Each case reads a small IR module, checks structural invariants (entry
 * block stays at 0, output is a permutation of all blocks, loop blocks remain
 * contiguous, edges point to the same block objects, ir_verify passes),
 * confirms identical interpreter results before and after ir_place_blocks,
 * and checks that a while loop lowers to a single backward conditional branch
 * with no unconditional jump inside the loop on x86_64, arm64, and riscv64.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

/* Maximum blocks used in unit test cases. */
#define TEST_MAX_BLOCKS 64U

/* One loaded test module with its diagnostic sink. */
struct program {
	struct zc_diag diag;
	FILE *log;
	struct ir_module module;
};

/* Expected block-set and interpreter outcome for one placement test. */
struct place_case {
	const char *label;
	const char *text;
	int expect_moved;
	int result;
};

/* Sum of 0..n-1 with a while loop; f(10) + f(0) = 45. */
static const char while_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = copy.i32 0\n"
    "  v3 = copy.i32 0\n"
    "  br b1\n"
    "b1:\n"
    "  v4 = icmp.slt.i32 v3, v1\n"
    "  cbr v4, b2, b3\n"
    "b2:\n"
    "  v2 = add.i32 v2, v3\n"
    "  v3 = add.i32 v3, 1\n"
    "  br b1\n"
    "b3:\n"
    "  ret v2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 10)\n"
    "  v2 = call.i32 $f(i32 0)\n"
    "  v3 = add.i32 v1, v2\n"
    "  ret v3\n"
    "}\n";

/* Sum of 0..n-1 as a for loop whose body precedes the test: 45. */
static const char for_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = copy.i32 0\n"
    "  v3 = copy.i32 0\n"
    "  br b2\n"
    "b1:\n"
    "  v2 = add.i32 v2, v3\n"
    "  v3 = add.i32 v3, 1\n"
    "  br b2\n"
    "b2:\n"
    "  v4 = icmp.slt.i32 v3, v1\n"
    "  cbr v4, b1, b3\n"
    "b3:\n"
    "  ret v2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 10)\n"
    "  ret v1\n"
    "}\n";

/* Do-while loop summing 0..n-1: f(10) = 45. */
static const char do_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = copy.i32 0\n"
    "  v3 = copy.i32 0\n"
    "  br b1\n"
    "b1:\n"
    "  v2 = add.i32 v2, v3\n"
    "  v3 = add.i32 v3, 1\n"
    "  v4 = icmp.slt.i32 v3, v1\n"
    "  cbr v4, b1, b2\n"
    "b2:\n"
    "  ret v2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 10)\n"
    "  ret v1\n"
    "}\n";

/* Two-level nested while loop: sum_{i<4, j<3} i*j = 18. */
static const char nested_while_text[] =
    "func $f global (i32 v1, i32 v2) -> i32 {\n"
    "b0:\n"
    "  v3 = copy.i32 0\n"
    "  v4 = copy.i32 0\n"
    "  br b1\n"
    "b1:\n"
    "  v5 = icmp.slt.i32 v4, v1\n"
    "  cbr v5, b2, b6\n"
    "b2:\n"
    "  v6 = copy.i32 0\n"
    "  br b3\n"
    "b3:\n"
    "  v7 = icmp.slt.i32 v6, v2\n"
    "  cbr v7, b4, b5\n"
    "b4:\n"
    "  v8 = mul.i32 v4, v6\n"
    "  v3 = add.i32 v3, v8\n"
    "  v6 = add.i32 v6, 1\n"
    "  br b3\n"
    "b5:\n"
    "  v4 = add.i32 v4, 1\n"
    "  br b1\n"
    "b6:\n"
    "  ret v3\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 4, i32 3)\n"
    "  ret v1\n"
    "}\n";

/* Loop containing if/else and an early return: f(5, 0) + f(5, 1) = 14 + (-1) = 13. */
static const char loop_ifelse_early_ret_text[] =
    "func $f global (i32 v1, i32 v2) -> i32 {\n"
    "b0:\n"
    "  v3 = copy.i32 0\n"
    "  v4 = copy.i32 0\n"
    "  br b1\n"
    "b1:\n"
    "  v5 = icmp.slt.i32 v4, v1\n"
    "  cbr v5, b2, b8\n"
    "b2:\n"
    "  v6 = icmp.ne.i32 v2, 0\n"
    "  cbr v6, b3, b4\n"
    "b3:\n"
    "  ret -1\n"
    "b4:\n"
    "  v7 = and.i32 v4, 1\n"
    "  cbr v7, b5, b6\n"
    "b5:\n"
    "  v3 = add.i32 v3, v4\n"
    "  br b7\n"
    "b6:\n"
    "  v8 = mul.i32 v4, 2\n"
    "  v3 = add.i32 v3, v8\n"
    "  br b7\n"
    "b7:\n"
    "  v4 = add.i32 v4, 1\n"
    "  br b1\n"
    "b8:\n"
    "  ret v3\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 5, i32 0)\n"
    "  v2 = call.i32 $f(i32 5, i32 1)\n"
    "  v3 = add.i32 v1, v2\n"
    "  ret v3\n"
    "}\n";

/* Loop containing a switch with an early return case: f(5) = 100 + 0 + 1 + 2 = 103. */
static const char switch_in_loop_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = copy.i32 0\n"
    "  v3 = copy.i32 0\n"
    "  br b1\n"
    "b1:\n"
    "  v4 = icmp.slt.i32 v3, v1\n"
    "  cbr v4, b2, b7\n"
    "b2:\n"
    "  switch.i32 v3 [0: b3, 3: b4] default b5\n"
    "b3:\n"
    "  v2 = add.i32 v2, 100\n"
    "  br b6\n"
    "b4:\n"
    "  ret v2\n"
    "b5:\n"
    "  v2 = add.i32 v2, v3\n"
    "  br b6\n"
    "b6:\n"
    "  v3 = add.i32 v3, 1\n"
    "  br b1\n"
    "b7:\n"
    "  ret v2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 5)\n"
    "  ret v1\n"
    "}\n";

/* Loop with two latches (continue): sum of even numbers 1..10 = 30. */
static const char two_latches_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = copy.i32 0\n"
    "  v3 = copy.i32 0\n"
    "  br b1\n"
    "b1:\n"
    "  v4 = icmp.slt.i32 v3, v1\n"
    "  cbr v4, b2, b5\n"
    "b2:\n"
    "  v3 = add.i32 v3, 1\n"
    "  v5 = and.i32 v3, 1\n"
    "  cbr v5, b3, b4\n"
    "b3:\n"
    "  br b1\n"
    "b4:\n"
    "  v2 = add.i32 v2, v3\n"
    "  br b1\n"
    "b5:\n"
    "  ret v2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 10)\n"
    "  ret v1\n"
    "}\n";

/* Irreducible loop entered at two points (b1 and b2): kept in original order. */
static const char irreducible_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = copy.i32 0\n"
    "  v3 = icmp.eq.i32 v1, 0\n"
    "  cbr v3, b1, b2\n"
    "b1:\n"
    "  v2 = add.i32 v2, 1\n"
    "  br b2\n"
    "b2:\n"
    "  v2 = add.i32 v2, 2\n"
    "  v4 = icmp.slt.i32 v2, 6\n"
    "  cbr v4, b1, b3\n"
    "b3:\n"
    "  ret v2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 0)\n"
    "  v2 = call.i32 $f(i32 1)\n"
    "  v3 = add.i32 v1, v2\n"
    "  ret v3\n"
    "}\n";

/* Acyclic diamond with all blocks reachable and no loops: f(1) + f(0) = 30. */
static const char diamond_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = icmp.ne.i32 v1, 0\n"
    "  cbr v2, b1, b2\n"
    "b1:\n"
    "  v3 = copy.i32 10\n"
    "  br b3\n"
    "b2:\n"
    "  v3 = copy.i32 20\n"
    "  br b3\n"
    "b3:\n"
    "  ret v3\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 1)\n"
    "  v2 = call.i32 $f(i32 0)\n"
    "  v3 = add.i32 v1, v2\n"
    "  ret v3\n"
    "}\n";

/* Single-block function: unchanged. */
static const char one_block_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = add.i32 v1, 7\n"
    "  ret v2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 5)\n"
    "  ret v1\n"
    "}\n";

/* Loop where a conditional back-branch leaves a second block inside the loop. */
static const char loop_contiguity_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = copy.i32 0\n"
    "  v3 = copy.i32 0\n"
    "  cbr v1, b1, b5\n"
    "b1:\n"
    "  v4 = icmp.slt.i32 v3, v1\n"
    "  cbr v4, b2, b4\n"
    "b2:\n"
    "  v2 = add.i32 v2, v3\n"
    "  v3 = add.i32 v3, 1\n"
    "  v5 = icmp.slt.i32 v3, 3\n"
    "  cbr v5, b1, b3\n"
    "b3:\n"
    "  ret v2\n"
    "b4:\n"
    "  v2 = add.i32 v2, 100\n"
    "  br b1\n"
    "b5:\n"
    "  ret -1\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 5)\n"
    "  v2 = call.i32 $f(i32 0)\n"
    "  v3 = add.i32 v1, v2\n"
    "  ret v3\n"
    "}\n";

static int program_open(struct program *program, const struct zc_target *target, const char *text);
static void program_close(struct program *program);
static struct ir_func *program_func(struct program *program, const char *name);
static void run_program(struct program *program, struct ir_interp_result *result);
static unsigned term_succ_count(const struct ir_inst *term);
static uint32_t term_succ_at(const struct ir_inst *term, unsigned index);
static uint32_t block_pos(const struct ir_func *func, const struct ir_block *block);
static void check_loop_contiguous(const struct ir_func *func, struct ir_block *const *loop_blocks, size_t count);
static void check_case(const struct place_case *row);
static void check_all_cases(void);
static void check_specific_shapes(void);
static void check_guards(void);
static void check_while_asm_target(const struct zc_target *target, const char *name, const char *uncond_prefix, const char *cond_prefix);
static void check_while_asm(void);

/* Parses text into an IR module targeting target and verifies it. */
static int
program_open(
	struct program *program,
	const struct zc_target *target,
	const char *text)
{
	int status;

	program->log = tmpfile();
	CHECK(program->log != NULL);
	zc_diag_init(&program->diag, "test_ir_place", program->log);
	ir_module_init(&program->module, target, &program->diag);
	status = ir_parse(text, strlen(text), "test_ir_place.ir", &program->module);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	status = ir_verify(&program->module, &program->diag);
	CHECK_I64(status, 0);

	return status;
}

/* Releases the module and diagnostic sink owned by program. */
static void
program_close(
	struct program *program)
{
	ir_module_free(&program->module);
	if (program->log != NULL)
		fclose(program->log);
}

/* Finds the defined function named name inside program->module. */
static struct ir_func *
program_func(
	struct program *program,
	const char *name)
{
	uint32_t sym;

	sym = ir_symbol_find(&program->module, name);
	CHECK(sym != IR_NONE);

	return ir_symbol_at(&program->module, sym)->func;
}

/* Runs the program's main function in the IR interpreter. */
static void
run_program(
	struct program *program,
	struct ir_interp_result *result)
{
	struct ir_interp_options options;
	int status;

	ir_interp_options_init(&options);
	status = ir_interp_run(&program->module, &options, result);
	CHECK_I64(status, 0);
}

/* Returns the number of target blocks of a terminator. */
static unsigned
term_succ_count(
	const struct ir_inst *term)
{
	if (term == NULL)
		return 0;

	if (term->op == IR_BR)
		return 1;

	if (term->op == IR_CBR)
		return 2;

	if (term->op == IR_SWITCH && term->switch_table != NULL)
		return term->switch_table->case_count + 1U;

	return 0;
}

/* Returns the index-th target block number of a terminator. */
static uint32_t
term_succ_at(
	const struct ir_inst *term,
	unsigned index)
{
	if (term->op == IR_BR)
		return term->a[0].u.block;

	if (term->op == IR_CBR)
		return term->a[1 + index].u.block;

	if (index < term->switch_table->case_count)
		return term->switch_table->cases[index].block;

	return term->switch_table->default_block;
}

/* Returns the current position of block inside func->blocks. */
static uint32_t
block_pos(
	const struct ir_func *func,
	const struct ir_block *block)
{
	uint32_t count;
	uint32_t index;

	count = ir_block_count(func);
	for (index = 0;
	     index < count;
	     index++) {
		if (ir_block_at(func, index) == block)
			return index;
	}

	return IR_NONE;
}

/* Verifies that all blocks in loop_blocks occupy one contiguous slice of func->blocks. */
static void
check_loop_contiguous(
	const struct ir_func *func,
	struct ir_block *const *loop_blocks,
	size_t count)
{
	uint32_t min_pos;
	uint32_t max_pos;
	uint32_t pos;
	size_t index;

	min_pos = IR_NONE;
	max_pos = 0;
	for (index = 0;
	     index < count;
	     index++) {
		pos = block_pos(func, loop_blocks[index]);
		CHECK(pos != IR_NONE);
		if (min_pos == IR_NONE || pos < min_pos)
			min_pos = pos;

		if (pos > max_pos)
			max_pos = pos;
	}

	CHECK_U64((uint64_t)(max_pos - min_pos + 1U), (uint64_t)count);
}

/* Checks permutation, entry, edge preservation, verification, and interpreter equivalence. */
static void
check_case(
	const struct place_case *row)
{
	struct program program;
	struct ir_func *func;
	struct ir_block *old_blocks[TEST_MAX_BLOCKS];
	struct ir_block *old_succs[TEST_MAX_BLOCKS][16];
	unsigned old_succ_counts[TEST_MAX_BLOCKS];
	unsigned char seen[TEST_MAX_BLOCKS];
	const struct ir_inst *term;
	struct ir_interp_result before;
	struct ir_interp_result after;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t pos;
	unsigned succ_index;
	unsigned changed;
	int status;

	status = program_open(&program, &zc_target_x86_64, row->text);
	if (status != 0) {
		program_close(&program);
		return;
	}

	run_program(&program, &before);
	CHECK_I64(before.status, IR_INTERP_EXIT);
	CHECK_I64(before.exit_code, row->result);

	func = program_func(&program, "f");
	block_count = ir_block_count(func);
	CHECK(block_count <= TEST_MAX_BLOCKS);

	/* Snapshot every block pointer and outgoing edge target pointer. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		old_blocks[block_number] = ir_block_at(func, block_number);
		term = ir_block_terminator(old_blocks[block_number]);
		old_succ_counts[block_number] = term_succ_count(term);
		CHECK(old_succ_counts[block_number] <= 16U);
		for (succ_index = 0;
		     succ_index < old_succ_counts[block_number];
		     succ_index++)
			old_succs[block_number][succ_index] = ir_block_at(func, term_succ_at(term, succ_index));
	}

	func->passes = IR_PASS_PLACE_ORDER;
	changed = ir_place_blocks(func);
	if (row->expect_moved != 0)
		CHECK(changed > 0U);
	else
		CHECK_U64(changed, 0);

	status = ir_verify(&program.module, &program.diag);
	CHECK_I64(status, 0);

	/* Entry block 0 must remain at index 0. */
	CHECK(ir_block_at(func, 0) == old_blocks[0]);

	/* New order must be a permutation of the original block pointers with matching indices. */
	memset(seen, 0, sizeof(seen));
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		pos = block_pos(func, old_blocks[block_number]);
		CHECK(pos < block_count);
		CHECK_U64(seen[pos], 0);
		seen[pos] = 1;
		CHECK_U64(ir_block_at(func, pos)->index, pos);

		/* Every terminator edge must still target the same block object. */
		term = ir_block_terminator(old_blocks[block_number]);
		CHECK_U64(term_succ_count(term), old_succ_counts[block_number]);
		for (succ_index = 0;
		     succ_index < old_succ_counts[block_number];
		     succ_index++)
			CHECK(ir_block_at(func, term_succ_at(term, succ_index)) == old_succs[block_number][succ_index]);
	}

	run_program(&program, &after);
	CHECK_I64(after.status, IR_INTERP_EXIT);
	CHECK_I64(after.exit_code, row->result);

	ir_interp_result_free(&before);
	ir_interp_result_free(&after);
	program_close(&program);
}

/* Runs the structural and interpreter checks across all loop and CFG shapes. */
static void
check_all_cases(void)
{
	static const struct place_case rows[] = {
		{ "while", while_text, 1, 45 },
		{ "for", for_text, 0, 45 },
		{ "do", do_text, 0, 45 },
		{ "nested while", nested_while_text, 1, 18 },
		{ "loop if/else + early ret", loop_ifelse_early_ret_text, 1, 15 },
		{ "switch in loop", switch_in_loop_text, 1, 103 },
		{ "two latches", two_latches_text, 1, 30 },
		{ "irreducible", irreducible_text, 0, 14 },
		{ "diamond", diamond_text, 1, 30 },
		{ "one block", one_block_text, 0, 12 },
		{ "loop contiguity", loop_contiguity_text, 1, 2 }
	};
	size_t index;

	for (index = 0;
	     index < ZC_COUNTOF(rows);
	     index++)
		check_case(&rows[index]);
}

/* Verifies exact placement invariants (header at loop end, contiguous loops, cold exits after loop). */
static void
check_specific_shapes(void)
{
	struct program program;
	struct ir_func *func;
	struct ir_block *b0;
	struct ir_block *b1;
	struct ir_block *b2;
	struct ir_block *b3;
	struct ir_block *b4;
	struct ir_block *b5;
	struct ir_block *b6;
	struct ir_block *b7;
	struct ir_block *loop_set[6];

	/* 1. while loop: order is [b0, b2, b1, b3], header b1 at end of {b2, b1}. */
	if (program_open(&program, &zc_target_x86_64, while_text) == 0) {
		func = program_func(&program, "f");
		b0 = ir_block_at(func, 0);
		b1 = ir_block_at(func, 1);
		b2 = ir_block_at(func, 2);
		b3 = ir_block_at(func, 3);
		func->passes = IR_PASS_PLACE_ORDER;
		CHECK_U64(ir_place_blocks(func), 2);
		CHECK(ir_block_at(func, 0) == b0);
		CHECK(ir_block_at(func, 1) == b2);
		CHECK(ir_block_at(func, 2) == b1);
		CHECK(ir_block_at(func, 3) == b3);
		program_close(&program);
	}

	/* 2. nested while loops: inner {b3, b4} and outer {b1..b5} contiguous, headers b3 and b1 at ends. */
	if (program_open(&program, &zc_target_x86_64, nested_while_text) == 0) {
		func = program_func(&program, "f");
		b0 = ir_block_at(func, 0);
		b1 = ir_block_at(func, 1);
		b2 = ir_block_at(func, 2);
		b3 = ir_block_at(func, 3);
		b4 = ir_block_at(func, 4);
		b5 = ir_block_at(func, 5);
		b6 = ir_block_at(func, 6);
		func->passes = IR_PASS_PLACE_ORDER;
		(void)ir_place_blocks(func);
		loop_set[0] = b3;
		loop_set[1] = b4;
		check_loop_contiguous(func, loop_set, 2);
		loop_set[0] = b1;
		loop_set[1] = b2;
		loop_set[2] = b3;
		loop_set[3] = b4;
		loop_set[4] = b5;
		check_loop_contiguous(func, loop_set, 5);
		CHECK(block_pos(func, b4) < block_pos(func, b3));
		CHECK(block_pos(func, b5) < block_pos(func, b1));
		CHECK(block_pos(func, b1) < block_pos(func, b6));
		CHECK(ir_block_at(func, 0) == b0);
		program_close(&program);
	}

	/* 3. two latches: header b1 placed right after the last latch b4, before exit b5. */
	if (program_open(&program, &zc_target_x86_64, two_latches_text) == 0) {
		func = program_func(&program, "f");
		b1 = ir_block_at(func, 1);
		b2 = ir_block_at(func, 2);
		b3 = ir_block_at(func, 3);
		b4 = ir_block_at(func, 4);
		b5 = ir_block_at(func, 5);
		func->passes = IR_PASS_PLACE_ORDER;
		(void)ir_place_blocks(func);
		loop_set[0] = b1;
		loop_set[1] = b2;
		loop_set[2] = b3;
		loop_set[3] = b4;
		check_loop_contiguous(func, loop_set, 4);
		CHECK_U64(block_pos(func, b1), block_pos(func, b4) + 1U);
		CHECK(block_pos(func, b1) < block_pos(func, b5));
		program_close(&program);
	}

	/* 4. loop with early return b3: loop {b1, b2, b4, b5, b6, b7} stays contiguous, b3 moves after loop. */
	if (program_open(&program, &zc_target_x86_64, loop_ifelse_early_ret_text) == 0) {
		func = program_func(&program, "f");
		b1 = ir_block_at(func, 1);
		b2 = ir_block_at(func, 2);
		b3 = ir_block_at(func, 3);
		b4 = ir_block_at(func, 4);
		b5 = ir_block_at(func, 5);
		b6 = ir_block_at(func, 6);
		b7 = ir_block_at(func, 7);
		func->passes = IR_PASS_PLACE_ORDER;
		(void)ir_place_blocks(func);
		loop_set[0] = b1;
		loop_set[1] = b2;
		loop_set[2] = b4;
		loop_set[3] = b5;
		loop_set[4] = b6;
		loop_set[5] = b7;
		check_loop_contiguous(func, loop_set, 6);
		CHECK(block_pos(func, b3) > block_pos(func, b1));
		program_close(&program);
	}

	/* 5. loop contiguity when conditional back-branch exits only after b4: b3 must not split {b1, b2, b4}. */
	if (program_open(&program, &zc_target_x86_64, loop_contiguity_text) == 0) {
		func = program_func(&program, "f");
		b1 = ir_block_at(func, 1);
		b2 = ir_block_at(func, 2);
		b3 = ir_block_at(func, 3);
		b4 = ir_block_at(func, 4);
		func->passes = IR_PASS_PLACE_ORDER;
		(void)ir_place_blocks(func);
		loop_set[0] = b1;
		loop_set[1] = b2;
		loop_set[2] = b4;
		check_loop_contiguous(func, loop_set, 3);
		CHECK(block_pos(func, b3) > block_pos(func, b4));
		program_close(&program);
	}
}

/* Verifies pass bit gating and returns-twice refusal. */
static void
check_guards(void)
{
	struct program program;
	struct ir_func *func;

	/* Without IR_PASS_PLACE_ORDER, while_text is untouched. */
	if (program_open(&program, &zc_target_x86_64, while_text) == 0) {
		func = program_func(&program, "f");
		func->passes = 0;
		CHECK_U64(ir_place_blocks(func), 0);
		program_close(&program);
	}

	/* Functions calling returns-twice are left in front-end order. */
	if (program_open(&program, &zc_target_x86_64, while_text) == 0) {
		func = program_func(&program, "f");
		func->passes = IR_PASS_PLACE_ORDER;
		func->calls_returns_twice = 1;
		CHECK_U64(ir_place_blocks(func), 0);
		program_close(&program);
	}
}

/* Compiles while_text for target and checks loop branch structure with and without IR_PASS_PLACE_ORDER. */
static void
check_while_asm_target(
	const struct zc_target *target,
	const char *name,
	const char *uncond_prefix,
	const char *cond_prefix)
{
	struct program program;
	struct zc_buf asm_on;
	struct zc_buf asm_off;
	const char *text_on;
	const char *text_off;
	const char *body_start;
	const char *loop_end;
	const char *cursor;
	const char *line_end;
	const char *main_start;
	char label_body[64];
	char label_body_def[64];
	char label_exit_def[64];
	uint32_t f_sym;
	int status;
	unsigned cond_count;
	unsigned uncond_count;
	size_t cond_len;
	size_t uncond_len;

	cond_len = strlen(cond_prefix);
	uncond_len = strlen(uncond_prefix);

	/* Compiles with IR_PASS_PLACE | IR_PASS_PLACE_ORDER (no test duplication). */
	if (program_open(&program, target, while_text) != 0) {
		program_close(&program);
		return;
	}
	f_sym = ir_symbol_find(&program.module, "f");
	CHECK(f_sym != IR_NONE);
	sprintf(label_body, ".L%lu.2", (unsigned long)f_sym);
	sprintf(label_body_def, ".L%lu.2:\n", (unsigned long)f_sym);
	sprintf(label_exit_def, ".L%lu.4:\n", (unsigned long)f_sym);
	program.module.passes = IR_PASS_PLACE | IR_PASS_PLACE_ORDER;
	program.module.no_inline = 1;
	ir_opt_run(&program.module, 2);
	zc_buf_init(&asm_on);
	status = cg_compile(&program.module, 1, &asm_on, &program.diag);
	CHECK_I64(status, 0);
	zc_buf_putc(&asm_on, '\0');
	text_on = (const char *)asm_on.data;

	/* Inside f's loop (between .L<sym>.1: and .L<sym>.3:), expect one backward conditional branch to .L<sym>.1 and no unconditional jump. */
	body_start = strstr(text_on, label_body_def);
	loop_end = strstr(text_on, label_exit_def);
	CHECK(body_start != NULL);
	CHECK(loop_end != NULL);
	CHECK(body_start < loop_end);
	if (body_start != NULL && loop_end != NULL && body_start < loop_end) {
		cond_count = 0;
		uncond_count = 0;
		cursor = body_start;
		while (cursor < loop_end) {
			line_end = strchr(cursor, '\n');

			if (line_end == NULL || line_end > loop_end)
				line_end = loop_end;

			if (strncmp(cursor, uncond_prefix, uncond_len) == 0)
				uncond_count++;
			else if (strncmp(cursor, cond_prefix, cond_len) == 0 &&
				 strstr(cursor, label_body) != NULL &&
				 strstr(cursor, label_body) < line_end)
				cond_count++;

			if (line_end == loop_end)
				break;

			cursor = line_end + 1;
		}
		if (uncond_count != 0 || cond_count != 1U)
			printf("  %s (place-order on): cond=%u uncond=%u\n%s\n", name, cond_count, uncond_count, text_on);

		CHECK_U64(uncond_count, 0);
		CHECK_U64(cond_count, 1);
	}
	zc_buf_free(&asm_on);
	program_close(&program);

	/* With IR_PASS_PLACE_ORDER off, the while loop must still have an unconditional jump inside f. */
	if (program_open(&program, target, while_text) != 0) {
		program_close(&program);
		return;
	}
	program.module.passes = IR_PASS_PLACE;
	program.module.no_inline = 1;
	ir_opt_run(&program.module, 2);
	zc_buf_init(&asm_off);
	status = cg_compile(&program.module, 1, &asm_off, &program.diag);
	CHECK_I64(status, 0);
	zc_buf_putc(&asm_off, '\0');
	text_off = (const char *)asm_off.data;
	main_start = strstr(text_off, "main:");
	CHECK(main_start != NULL);
	if (main_start != NULL) {
		uncond_count = 0;
		cursor = text_off;
		while (cursor < main_start) {
			if (strncmp(cursor, uncond_prefix, uncond_len) == 0)
				uncond_count++;

			cursor = strchr(cursor, '\n');
			if (cursor == NULL || cursor >= main_start)
				break;

			cursor++;
		}
		CHECK(uncond_count >= 1U);
	}
	zc_buf_free(&asm_off);
	program_close(&program);
}

/* Checks the single-branch loop emission on x86_64, arm64, and riscv64. */
static void
check_while_asm(void)
{
	check_while_asm_target(&zc_target_x86_64, "x86_64", "\tjmp\t", "\tj");
	check_while_asm_target(&zc_target_arm64, "arm64", "\tb\t", "\tb.");
	check_while_asm_target(&zc_target_riscv64, "riscv64", "\tj\t", "\tb");
}

int
main(void)
{
	check_all_cases();
	check_specific_shapes();
	check_guards();
	check_while_asm();
	return check_report("test_ir_place");
}
