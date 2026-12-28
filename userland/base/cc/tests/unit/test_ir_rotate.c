/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the copying of the tests of loops to their ends.
 *
 * Each case writes a small program in the IR text form, runs it in the IR
 * interpreter, applies ir_copy_loop_tests to its function f, verifies the
 * module and runs it again: the result must not change.  The number of
 * copies and the shape of the function are checked beside it.  The expected
 * results are worked out by hand from the loops.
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

/* One program read from text, with the sink its diagnostics go to. */
struct program {
	struct zc_diag diag;
	FILE *log;
	struct ir_module module;
};

/*
 * One program with loops whose tests are copied: what it is, its text, how
 * many copies the pass makes and what main returns.
 */
struct loop_case {
	const char *label;
	const char *text;
	unsigned copies;
	int result;
};

/* The sum of 0 to n - 1, a while statement; main adds f(10) = 45 and f(0) = 0. */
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

/* The same sum as a for statement, whose body is numbered below its test: 45. */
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

/* The sum of i * j for i below n and j below m, two for statements: (0+1+2+3) * (0+1+2) = 18. */
static const char nested_text[] =
    "func $f global (i32 v1, i32 v2) -> i32 {\n"
    "b0:\n"
    "  v3 = copy.i32 0\n"
    "  v4 = copy.i32 0\n"
    "  br b4\n"
    "b1:\n"
    "  v5 = copy.i32 0\n"
    "  br b3\n"
    "b2:\n"
    "  v6 = mul.i32 v4, v5\n"
    "  v3 = add.i32 v3, v6\n"
    "  v5 = add.i32 v5, 1\n"
    "  br b3\n"
    "b3:\n"
    "  v7 = icmp.slt.i32 v5, v2\n"
    "  cbr v7, b2, b5\n"
    "b4:\n"
    "  v8 = icmp.slt.i32 v4, v1\n"
    "  cbr v8, b1, b6\n"
    "b5:\n"
    "  v4 = add.i32 v4, 1\n"
    "  br b4\n"
    "b6:\n"
    "  ret v3\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 4, i32 3)\n"
    "  ret v1\n"
    "}\n";

/* A continue statement, so two ways back: the sum of the even numbers up to 10, 30. */
static const char continue_text[] =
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

/* Two continue statements, so three ways back and two copies: the even numbers up to 10 but 4, 26. */
static const char three_ways_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = copy.i32 0\n"
    "  v3 = copy.i32 0\n"
    "  br b1\n"
    "b1:\n"
    "  v4 = icmp.slt.i32 v3, v1\n"
    "  cbr v4, b2, b7\n"
    "b2:\n"
    "  v3 = add.i32 v3, 1\n"
    "  v5 = and.i32 v3, 1\n"
    "  cbr v5, b3, b4\n"
    "b3:\n"
    "  br b1\n"
    "b4:\n"
    "  v6 = icmp.eq.i32 v3, 4\n"
    "  cbr v6, b5, b6\n"
    "b5:\n"
    "  br b1\n"
    "b6:\n"
    "  v2 = add.i32 v2, v3\n"
    "  br b1\n"
    "b7:\n"
    "  ret v2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 10)\n"
    "  ret v1\n"
    "}\n";

/* A test joined by &&, whose first comparison alone is copied: i stops at 8 since 64 is not below 50, so 0+...+7 = 28. */
static const char and_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = copy.i32 0\n"
    "  v3 = copy.i32 0\n"
    "  br b1\n"
    "b1:\n"
    "  v4 = icmp.slt.i32 v3, v1\n"
    "  cbr v4, b2, b4\n"
    "b2:\n"
    "  v5 = mul.i32 v3, v3\n"
    "  v6 = icmp.slt.i32 v5, 50\n"
    "  cbr v6, b3, b4\n"
    "b3:\n"
    "  v2 = add.i32 v2, v3\n"
    "  v3 = add.i32 v3, 1\n"
    "  br b1\n"
    "b4:\n"
    "  ret v2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 100)\n"
    "  ret v1\n"
    "}\n";

/* A test of exactly 8 instructions, i + 6 < 16: the sum of 0 to 9, 45. */
static const char eight_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = copy.i32 0\n"
    "  v3 = copy.i32 0\n"
    "  br b1\n"
    "b1:\n"
    "  v4 = add.i32 v3, 1\n"
    "  v5 = add.i32 v4, 1\n"
    "  v6 = add.i32 v5, 1\n"
    "  v7 = add.i32 v6, 1\n"
    "  v8 = add.i32 v7, 1\n"
    "  v9 = add.i32 v8, 1\n"
    "  v10 = icmp.slt.i32 v9, v1\n"
    "  cbr v10, b2, b3\n"
    "b2:\n"
    "  v2 = add.i32 v2, v3\n"
    "  v3 = add.i32 v3, 1\n"
    "  br b1\n"
    "b3:\n"
    "  ret v2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 16)\n"
    "  ret v1\n"
    "}\n";

/* A test of 9 instructions, i + 7 < 16, too long to copy: the sum of 0 to 8, 36. */
static const char nine_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = copy.i32 0\n"
    "  v3 = copy.i32 0\n"
    "  br b1\n"
    "b1:\n"
    "  v4 = add.i32 v3, 1\n"
    "  v5 = add.i32 v4, 1\n"
    "  v6 = add.i32 v5, 1\n"
    "  v7 = add.i32 v6, 1\n"
    "  v8 = add.i32 v7, 1\n"
    "  v9 = add.i32 v8, 1\n"
    "  v10 = add.i32 v9, 1\n"
    "  v11 = icmp.slt.i32 v10, v1\n"
    "  cbr v11, b2, b3\n"
    "b2:\n"
    "  v2 = add.i32 v2, v3\n"
    "  v3 = add.i32 v3, 1\n"
    "  br b1\n"
    "b3:\n"
    "  ret v2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 16)\n"
    "  ret v1\n"
    "}\n";

/* The value of the test, i + 1, is read in the body too: the sum of 1 to 10, 55. */
static const char shared_value_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = copy.i32 0\n"
    "  v3 = copy.i32 0\n"
    "  br b1\n"
    "b1:\n"
    "  v4 = add.i32 v3, 1\n"
    "  v5 = icmp.sle.i32 v4, v1\n"
    "  cbr v5, b2, b3\n"
    "b2:\n"
    "  v2 = add.i32 v2, v4\n"
    "  v3 = copy.i32 v4\n"
    "  br b1\n"
    "b3:\n"
    "  ret v2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 10)\n"
    "  ret v1\n"
    "}\n";

/* A loop counting a volatile object down from 5: 5 rounds. */
static const char volatile_text[] =
    "object $count size 4 align 4 local {\n"
    "  bytes 05 00 00 00\n"
    "}\n"
    "func $f global () -> i32 {\n"
    "b0:\n"
    "  v1 = copy.i32 0\n"
    "  br b1\n"
    "b1:\n"
    "  v2 = load.i32 [$count] align 4 !volatile\n"
    "  v3 = icmp.ne.i32 v2, 0\n"
    "  cbr v3, b2, b3\n"
    "b2:\n"
    "  v4 = load.i32 [$count] align 4\n"
    "  v5 = sub.i32 v4, 1\n"
    "  store.i32 [$count], v5 align 4\n"
    "  v1 = add.i32 v1, 1\n"
    "  br b1\n"
    "b3:\n"
    "  ret v1\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f()\n"
    "  ret v1\n"
    "}\n";

/* A loop entered at two places: whichever way it is entered, v2 ends at 10, and main adds the two. */
static const char two_entries_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  v2 = copy.i32 0\n"
    "  cbr v1, b2, b1\n"
    "b1:\n"
    "  v2 = add.i32 v2, 1\n"
    "  br b2\n"
    "b2:\n"
    "  v3 = icmp.slt.i32 v2, 10\n"
    "  cbr v3, b1, b3\n"
    "b3:\n"
    "  ret v2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 1)\n"
    "  v2 = call.i32 $f(i32 0)\n"
    "  v3 = add.i32 v1, v2\n"
    "  ret v3\n"
    "}\n";

/* A plain branch to an earlier block that is no loop: nothing is copied, and the result is 2. */
static const char forward_text[] =
    "func $f global (i32 v1) -> i32 {\n"
    "b0:\n"
    "  br b2\n"
    "b1:\n"
    "  v2 = icmp.eq.i32 v1, 0\n"
    "  cbr v2, b3, b4\n"
    "b2:\n"
    "  br b1\n"
    "b3:\n"
    "  ret 1\n"
    "b4:\n"
    "  ret 2\n"
    "}\n"
    "func $main global () -> i32 {\n"
    "b0:\n"
    "  v1 = call.i32 $f(i32 5)\n"
    "  ret v1\n"
    "}\n";

static int program_open(struct program *program, const char *text);
static void program_close(struct program *program);
static struct ir_func *program_func(struct program *program, const char *name);
static void print_func_text(struct program *program, const char *name, struct zc_buf *out);
static void run_program(struct program *program, struct ir_interp_result *result);
static unsigned copy_tests_of_f(struct program *program);
static void expect_case(const struct loop_case *row);
static void expect_cases(void);
static void expect_shape_of_for(void);
static void expect_renaming(void);
static void expect_second_call(void);
static void expect_volatile_count(void);
static unsigned count_volatile_loads(const struct ir_block *block);
static void expect_refused(const char *label, const char *head, const char *body);
static void expect_refusals(void);
static void expect_bit_off(void);
static void expect_pipeline(void);

/*
 * Runs the tests of the copying of loop tests.
 */
int
main(void)
{
	/* The programs keep their results, and the copies have their shape. */
	expect_cases();
	expect_shape_of_for();
	expect_renaming();
	expect_second_call();
	expect_volatile_count();

	/* What is not copied, and the pass switched off or in the pipeline. */
	expect_refusals();
	expect_bit_off();
	expect_pipeline();

	/* Reports the overall test result. */
	return check_report("test_ir_rotate");
}

/* Reads and verifies a program for x86_64; returns 0 when both worked. */
static int
program_open(
	struct program *program,
	const char *text)
{
	const struct zc_target *target;
	int status;

	target = zc_target_find("x86_64");
	program->log = tmpfile();
	zc_diag_init(&program->diag, "test_ir_rotate", program->log);
	ir_module_init(&program->module, target, &program->diag);

	/* A program that does not read or verify is a mistake of the test. */
	status = ir_parse(text, strlen(text), "test.ir", &program->module);
	CHECK_I64(status, 0);
	if (status != 0) {
		printf("  program did not read:\n%s\n", text);
		return -1;
	}

	status = ir_verify(&program->module, &program->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		printf("  program did not verify:\n%s\n", text);
		return -1;
	}

	/* Succeeded: the program is ready. */
	return 0;
}

/* Frees the module and closes the log. */
static void
program_close(
	struct program *program)
{
	ir_module_free(&program->module);
	fclose(program->log);
}

/* Returns the body of the function called name. */
static struct ir_func *
program_func(
	struct program *program,
	const char *name)
{
	struct ir_symbol *symbol;
	uint32_t number;

	number = ir_symbol_find(&program->module, name);
	CHECK(number != IR_NONE);
	symbol = ir_symbol_at(&program->module, number);

	/* The body of the symbol. */
	return symbol->func;
}

/* Writes the text of one function into out, which the caller frees. */
static void
print_func_text(
	struct program *program,
	const char *name,
	struct zc_buf *out)
{
	struct ir_func *func;

	func = program_func(program, name);
	zc_buf_init(out);
	ir_print_func(&program->module, func, out);
	zc_buf_putc(out, 0);
}

/* Runs main in the interpreter. */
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

/* Switches the pass on for f, applies it and verifies the module; returns the copies made. */
static unsigned
copy_tests_of_f(
	struct program *program)
{
	struct ir_func *func;
	unsigned copies;
	int status;

	func = program_func(program, "f");
	func->passes = IR_PASS_LOOP_TEST;
	copies = ir_copy_loop_tests(func);
	status = ir_verify(&program->module, &program->diag);
	CHECK_I64(status, 0);

	/* The number of copies made. */
	return copies;
}

/* Runs a program before and after the pass, expecting its result both times and its number of copies. */
static void
expect_case(
	const struct loop_case *row)
{
	struct program program;
	struct ir_interp_result before;
	struct ir_interp_result after;
	unsigned copies;
	int status;

	status = program_open(&program, row->text);
	if (status != 0) {
		program_close(&program);
		return;
	}

	run_program(&program, &before);
	CHECK_I64(before.status, IR_INTERP_EXIT);
	CHECK_I64(before.exit_code, row->result);

	/* The pass changes the number of blocks' instructions but never the result. */
	copies = copy_tests_of_f(&program);
	if (copies != row->copies)
		printf("  %s: %u copies\n", row->label, copies);

	CHECK_U64(copies, row->copies);
	run_program(&program, &after);
	CHECK_I64(after.status, IR_INTERP_EXIT);
	CHECK_I64(after.exit_code, row->result);

	ir_interp_result_free(&before);
	ir_interp_result_free(&after);
	program_close(&program);
}

/* The loops of every form keep their results. */
static void
expect_cases(void)
{
	static const struct loop_case rows[] = {
		{ "while", while_text, 1, 45 },
		{ "for", for_text, 1, 45 },
		{ "nested for", nested_text, 2, 18 },
		{ "continue", continue_text, 2, 30 },
		{ "three ways back", three_ways_text, 2, 26 },
		{ "&&", and_text, 1, 28 },
		{ "eight instructions", eight_text, 1, 45 },
		{ "nine instructions", nine_text, 0, 36 },
		{ "a value read in the body", shared_value_text, 1, 55 },
		{ "volatile", volatile_text, 1, 5 },
		{ "two entries", two_entries_text, 1, 20 },
		{ "no loop", forward_text, 0, 2 }
	};
	size_t index;

	/* Each row stands on its own module. */
	for (index = 0; index < ZC_COUNTOF(rows); index++)
		expect_case(&rows[index]);
}

/* The way back of a for statement ends in the comparison with a new register and the branch of the test. */
static void
expect_shape_of_for(void)
{
	struct program program;
	const struct ir_block *latch;
	const struct ir_inst *compare;
	const struct ir_inst *branch;
	const struct ir_inst *original;
	uint32_t count;
	int status;

	status = program_open(&program, for_text);
	if (status != 0) {
		program_close(&program);
		return;
	}

	copy_tests_of_f(&program);
	latch = ir_block_at(program_func(&program, "f"), 1);
	count = ir_inst_count(latch);
	CHECK_U64(count, 4);
	compare = ir_inst_at(latch, count - 2);
	branch = ir_block_terminator(latch);
	original = ir_inst_at(ir_block_at(program_func(&program, "f"), 2), 0);

	/* The copy compares into a register of its own and branches as the test does. */
	CHECK_I64(compare->op, IR_ICMP);
	CHECK(compare->result != original->result);
	CHECK_I64(branch->op, IR_CBR);
	CHECK_U64(branch->a[0].u.vreg, compare->result);
	CHECK_U64(branch->a[1].u.block, 1);
	CHECK_U64(branch->a[2].u.block, 3);

	program_close(&program);
}

/* A value the body reads keeps its number; the comparison does not. */
static void
expect_renaming(void)
{
	struct program program;
	const struct ir_block *header;
	const struct ir_block *latch;
	const struct ir_inst *add;
	const struct ir_inst *compare;
	uint32_t count;
	int status;

	status = program_open(&program, shared_value_text);
	if (status != 0) {
		program_close(&program);
		return;
	}

	copy_tests_of_f(&program);
	header = ir_block_at(program_func(&program, "f"), 1);
	latch = ir_block_at(program_func(&program, "f"), 2);
	count = ir_inst_count(latch);
	CHECK_U64(count, 5);
	add = ir_inst_at(latch, count - 3);
	compare = ir_inst_at(latch, count - 2);

	/* The sum i + 1 is read by the body, so it is written into the same register. */
	CHECK_I64(add->op, IR_ADD);
	CHECK_U64(add->result, ir_inst_at(header, 0)->result);
	CHECK_U64(compare->a[0].u.vreg, add->result);
	CHECK(compare->result != ir_inst_at(header, 1)->result);

	program_close(&program);
}

/* A loop with two ways back or fewer is done after one call. */
static void
expect_second_call(void)
{
	struct program program;
	unsigned copies;
	int status;

	status = program_open(&program, continue_text);
	if (status != 0) {
		program_close(&program);
		return;
	}

	copies = copy_tests_of_f(&program);
	CHECK_U64(copies, 2);
	copies = copy_tests_of_f(&program);
	CHECK_U64(copies, 0);

	program_close(&program);
}

/* Returns the number of volatile loads in a block. */
static unsigned
count_volatile_loads(
	const struct ir_block *block)
{
	const struct ir_inst *inst;
	uint32_t index;
	uint32_t count;
	unsigned loads;

	/* Looks at every instruction of the block. */
	loads = 0;
	count = ir_inst_count(block);
	for (index = 0;
	     index < count;
	     index++) {
		inst = ir_inst_at(block, index);
		if (inst->op == IR_LOAD && (inst->flags & IR_FLAG_VOLATILE) != 0)
			loads++;
	}

	/* The loads found. */
	return loads;
}

/*
 * A volatile load of the test still runs once a round: the test and its copy
 * hold one each, and a round runs one instruction fewer, the branch to the
 * test.
 */
static void
expect_volatile_count(void)
{
	struct program program;
	struct ir_interp_result before;
	struct ir_interp_result after;
	struct ir_func *func;
	int status;

	status = program_open(&program, volatile_text);
	if (status != 0) {
		program_close(&program);
		return;
	}

	run_program(&program, &before);
	copy_tests_of_f(&program);
	func = program_func(&program, "f");
	CHECK_U64(count_volatile_loads(ir_block_at(func, 1)), 1);
	CHECK_U64(count_volatile_loads(ir_block_at(func, 2)), 1);
	run_program(&program, &after);

	/* The loop runs 5 rounds. */
	CHECK_U64(after.steps, before.steps - 5);

	ir_interp_result_free(&before);
	ir_interp_result_free(&after);
	program_close(&program);
}

/* A loop whose test holds body, in a function with the attribute words head, is left as it is. */
static void
expect_refused(
	const char *label,
	const char *head,
	const char *body)
{
	static const char format[] =
	    "object $obj size 4 align 4 local zero\n"
	    "declare func $g\n"
	    "func $f global %s(i32 v1) -> i32 {\n"
	    "  slot s0 size 4 align 4 taken\n"
	    "b0:\n"
	    "  v2 = copy.i32 0\n"
	    "  br b1\n"
	    "b1:\n"
	    "%s"
	    "  v9 = icmp.slt.i32 v2, v1\n"
	    "  cbr v9, b2, b3\n"
	    "b2:\n"
	    "  v2 = add.i32 v2, 1\n"
	    "  br b1\n"
	    "b3:\n"
	    "  ret v2\n"
	    "}\n";
	struct program program;
	struct zc_buf before;
	struct zc_buf after;
	char text[1024];
	unsigned copies;
	int status;

	sprintf(text, format, head, body);
	status = program_open(&program, text);
	if (status != 0) {
		program_close(&program);
		return;
	}

	print_func_text(&program, "f", &before);
	copies = copy_tests_of_f(&program);
	print_func_text(&program, "f", &after);
	if (copies != 0)
		printf("  %s: %u copies\n", label, copies);

	CHECK_U64(copies, 0);
	CHECK_STR((const char *)after.data, (const char *)before.data);

	zc_buf_free(&before);
	zc_buf_free(&after);
	program_close(&program);
}

/* Tests holding anything that may not be written twice, and functions that return twice, are left as they are. */
static void
expect_refusals(void)
{
	expect_refused("store", "", "  store.i32 [$obj+0], v2 align 4\n");
	expect_refused("volatile store", "", "  store.i32 [$obj+0], v2 align 4 !volatile\n");
	expect_refused("call", "", "  v3 = call.i32 $g()\n");
	expect_refused("atomic", "", "  v3 = atomic.load.i32 [$obj] relaxed\n");
	expect_refused("fence", "", "  fence seq_cst\n");
	expect_refused("asm", "", "  asm \"\" () memory\n");
	expect_refused("slotaddr", "", "  v3 = slotaddr s0\n");
	expect_refused("globaladdr", "", "  v3 = globaladdr $obj\n");
	expect_refused("returns twice", "returnstwice ", "");
}

/* A function whose set has no bit for the pass is not changed. */
static void
expect_bit_off(void)
{
	struct program program;
	struct zc_buf before;
	struct zc_buf after;
	struct ir_func *func;
	unsigned copies;
	int status;

	status = program_open(&program, while_text);
	if (status != 0) {
		program_close(&program);
		return;
	}

	print_func_text(&program, "f", &before);
	func = program_func(&program, "f");
	func->passes = 0;
	copies = ir_copy_loop_tests(func);
	print_func_text(&program, "f", &after);
	CHECK_U64(copies, 0);
	CHECK_STR((const char *)after.data, (const char *)before.data);

	zc_buf_free(&before);
	zc_buf_free(&after);
	program_close(&program);
}

/*
 * In the pipeline the pass runs for a module whose set has it, and the test
 * then reached only from the entry joins the entry, so that no plain branch
 * to a test is left.
 */
static void
expect_pipeline(void)
{
	struct program program;
	struct ir_interp_result after;
	const struct ir_block *block;
	const struct ir_inst *terminator;
	const struct ir_inst *target_end;
	struct ir_func *func;
	uint32_t block_number;
	uint32_t block_count;
	unsigned branches;
	int status;

	status = program_open(&program, for_text);
	if (status != 0) {
		program_close(&program);
		return;
	}

	/* The inliner would fold f into main, so it is kept out. */
	program.module.passes = IR_PASS_LOOP_TEST;
	program.module.no_inline = 1;
	ir_opt_run(&program.module, 1);
	status = ir_verify(&program.module, &program.diag);
	CHECK_I64(status, 0);

	func = program_func(&program, "f");
	block_count = ir_block_count(func);
	branches = 0;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		terminator = ir_block_terminator(block);
		if (terminator->op == IR_CBR)
			branches++;

		if (terminator->op != IR_BR)
			continue;

		target_end = ir_block_terminator(ir_block_at(func, terminator->a[0].u.block));
		CHECK(target_end->op != IR_CBR);
	}

	/* The test on entry and its copy at the end of the body. */
	CHECK_U64(branches, 2);

	run_program(&program, &after);
	CHECK_I64(after.status, IR_INTERP_EXIT);
	CHECK_I64(after.exit_code, 45);
	ir_interp_result_free(&after);
	program_close(&program);
}
