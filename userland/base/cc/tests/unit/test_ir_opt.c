/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the -O1 passes.
 *
 * Each test writes a small program in the IR text form, reads and verifies
 * it, runs one pass (or the whole pipeline) and looks at the result: the
 * text of the function when the expected shape is short, otherwise the
 * operation and operands of the instructions that matter.  Whatever a pass
 * does, the module must still verify, and a program that is run must give
 * the same result before and after.  The expected constants are worked out
 * by hand from the two's-complement rules and IEEE 754 (the bit patterns are
 * written as hexadecimal numbers), not by running the code under test.  The
 * equivalence test compiles the conformance programs of tests/c90 for each
 * target, runs them in the interpreter without and with the passes and
 * compares what they print and how they end.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dirent.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

/* The room for one generated program text. */
#define TEXT_SIZE 4096

/* The passes a test can run by themselves. */
#define PASS_CFG 1
#define PASS_PROMOTE 2
#define PASS_FOLD 3
#define PASS_COPY 4
#define PASS_DCE 5
#define PASS_ALL 6
#define PASS_CSE 7
#define PASS_SINGLE 8
#define PASS_THREAD 9
#define PASS_RELEASE 10

/*
 * One module read from text, with the sink its diagnostics go to; closed by
 * fixture_close whether or not it parsed (fixture_open always sets it up).
 */
struct fixture {
	struct zc_diag diag;
	FILE *log;
	struct ir_module module;
	struct pp_options pp_options;	/* a program compiled from C keeps its preprocessor, whose strings the locations point into */
	struct pp_state *pp;
	char *libc_dir;
	char *include_dir;
};

/*
 * One row of the integer folding table: the operation, the type, the
 * operands and the expected result, all as bit patterns worked out by hand.
 */
struct int_row {
	const char *op;
	const char *type;
	unsigned long left;
	unsigned long right;
	unsigned long expected;
};

/*
 * One row of the integer comparison table.
 */
struct compare_row {
	const char *cond;
	const char *type;
	unsigned long left;
	unsigned long right;
	int expected;
};

/*
 * One row of the integer conversion table: the operation, the result type,
 * the operand type, the operand and the expected result.
 */
struct convert_row {
	const char *op;
	const char *to;
	const char *from;
	unsigned long value;
	unsigned long expected;
};

/*
 * One row of the floating folding tables: the operation, the type, the
 * operands and the expected bits as (high, low) pairs of the object bytes
 * (the high word is 0 for the formats of 64 bits or fewer).
 */
struct float_row {
	const char *op;
	const char *type;
	unsigned long left_high;
	unsigned long left_low;
	unsigned long right_high;
	unsigned long right_low;
	unsigned long expected_high;
	unsigned long expected_low;
};

/*
 * One program that must trap: what it is, its body and the operation that
 * must survive folding.
 */
struct trap_case {
	const char *label;
	const char *body;
	enum ir_op op;
};

/*
 * One row of the identity table: the operation, its two operands as text,
 * and what folding must make of it.
 */
struct identity_row {
	const char *op;
	const char *left;
	const char *right;
	int expected;
};

/* What an identity row expects: a copy of the register v1, the constant 0, or no change. */
enum identity_result {
	COPY_OF_V1,
	ZERO,
	UNCHANGED
};

static const char *text_of(const struct zc_buf *buffer);
static void show_log(FILE *log);
static int fixture_open(struct fixture *fixture, const struct zc_target *target, const char *text, int verify);
static void fixture_close(struct fixture *fixture);
static struct ir_func *test_func(struct fixture *fixture, const char *name);
static unsigned run_pass(struct fixture *fixture, int pass);
static void verify_fixture(struct fixture *fixture);
static void print_function(struct fixture *fixture, const char *name, struct zc_buf *out);
static const struct ir_inst *find_def(const struct ir_func *func, ir_vreg vreg);
static unsigned count_op(const struct ir_func *func, enum ir_op op);
static unsigned count_all(const struct ir_func *func);
static int run_module(struct fixture *fixture, struct ir_interp_result *result);
static void reason_of(const char *message, char *reason, size_t size);
static void expect_same_result(const char *label, const struct ir_interp_result *before, const struct ir_interp_result *after);
static unsigned expect_pass_keeps_meaning(const char *label, const char *text, int pass, int expected_exit);
static void expect_function_text(const char *label, const char *text, int pass, const char *expected);
static void expect_pass_result(const char *label, const char *text, int pass, const char *expected, unsigned expected_changes);
static void check_int_row(const struct int_row *row);
static void format_float_text(char *text, const struct float_row *row, int binary);
static void check_float_row(const struct zc_target *target, const struct float_row *row, int binary);
static void check_float_kept(const struct zc_target *target, const struct float_row *row, int binary, enum ir_op op);
static void verify_all_passes(const char *label, const char *text, const struct zc_target *target);
static char *tree_path(const char *relative);
static int fixture_open_c(struct fixture *fixture, const struct zc_target *target, const char *path);
static void check_equivalent_pair(const char *label, struct fixture *plain, struct fixture *optimized, int expect_exit_zero, int reparse, int no_inline, unsigned long *before_count, unsigned long *after_count);
static void check_equivalent_text(const char *label, const char *text, const struct zc_target *target, unsigned long *before_count, unsigned long *after_count);
static void check_equivalent_c(const char *label, const char *path, const struct zc_target *target, int no_inline, unsigned long *before_count, unsigned long *after_count);
static int is_single_program(const char *file);
static int sort_names(const void *left, const void *right);
static void expect_range(uint32_t first, uint32_t last, unsigned mask);
static void expect_general_regs(const char *label, const char *text, int general_regs, int level, const char *expected);

/*
 * Returns the bytes of a buffer as the text they hold (the caller wrote a NUL after them).
 */
static const char *
text_of(
	const struct zc_buf *buffer)
{
	/* The buffer holds unsigned bytes; the text is read as characters. */
	return (const char *)buffer->data;
}

/*
 * Copies what a diagnostic file holds to the test's output, so that a program
 * that does not read or verify says why.
 */
static void
show_log(
	FILE *log)
{
	char line[256];
	char *got;

	/* Reads the file again from its start, a line at a time. */
	fflush(log);
	rewind(log);
	got = fgets(line, sizeof(line), log);
	while (got != NULL) {
		printf("  %s", line);
		got = fgets(line, sizeof(line), log);
	}
}

/*
 * Reads text into a new module of target and, when asked, verifies it; returns 0 when both worked.
 *
 * The caller closes the fixture whether or not this succeeded.
 */
static int
fixture_open(
	struct fixture *fixture,
	const struct zc_target *target,
	const char *text,
	int verify)
{
	int parsed;
	int verified;

	/* The diagnostics are written to a temporary file. */
	memset(&fixture->pp_options, 0, sizeof(fixture->pp_options));
	fixture->pp = NULL;
	fixture->libc_dir = NULL;
	fixture->include_dir = NULL;
	fixture->log = tmpfile();
	zc_diag_init(&fixture->diag, "test_ir_opt", fixture->log);
	ir_module_init(&fixture->module, target, &fixture->diag);

	/* Reads the program. */
	parsed = ir_parse(text, strlen(text), "test.ir", &fixture->module);
	CHECK_I64(parsed, 0);
	if (parsed != 0) {
		show_log(fixture->log);
		printf("  program did not read:\n%s\n", text);
		return -1;
	}

	/* Checks it against the IR rules when asked to. */
	if (!verify)
		return 0;

	verified = ir_verify(&fixture->module, &fixture->diag);
	CHECK_I64(verified, 0);
	if (verified != 0) {
		show_log(fixture->log);
		printf("  program did not verify:\n%s\n", text);
		return -1;
	}

	/* Succeeded: the module is read and, when asked, verified. */
	return 0;
}

/*
 * Frees the module and closes the log.
 */
static void
fixture_close(
	struct fixture *fixture)
{
	/* The module goes first, then the preprocessor its locations point into. */
	ir_module_free(&fixture->module);
	if (fixture->pp != NULL) {
		pp_close(fixture->pp);
		pp_options_free(&fixture->pp_options);
		free(fixture->libc_dir);
		free(fixture->include_dir);
	}

	fclose(fixture->log);
}

/*
 * Returns the body of the defined function name of the fixture, or NULL after a failed check.
 */
static struct ir_func *
test_func(
	struct fixture *fixture,
	const char *name)
{
	struct ir_symbol *symbol;
	uint32_t number;

	/* Finds the symbol by name. */
	number = ir_symbol_find(&fixture->module, name);
	CHECK(number != IR_NONE);
	if (number == IR_NONE)
		return NULL;

	symbol = ir_symbol_at(&fixture->module, number);
	CHECK(symbol->func != NULL);

	/* The body, or NULL when the symbol is only declared. */
	return symbol->func;
}

/*
 * Runs one pass over every defined function of the fixture; returns the changes it reports.
 */
static unsigned
run_pass(
	struct fixture *fixture,
	int pass)
{
	struct ir_symbol *symbol;
	uint32_t count;
	uint32_t index;
	unsigned changes;

	changes = 0;

	/* The whole pipeline is one call for the module. */
	if (pass == PASS_ALL) {
		ir_opt_run(&fixture->module, 1);
		return 0;
	}

	/* One pass is run on each function in turn. */
	count = ir_symbol_count(&fixture->module);
	for (index = 0;
	     index < count;
	     index++) {
		symbol = ir_symbol_at(&fixture->module, index);
		if (symbol->func == NULL)
			continue;

		switch (pass) {
		case PASS_CFG:
			changes += ir_opt_simplify_cfg(symbol->func);
			break;

		case PASS_PROMOTE:
			changes += ir_opt_promote(symbol->func);
			break;

		case PASS_FOLD:
			changes += ir_opt_fold(&fixture->module, symbol->func);
			break;

		case PASS_COPY:
			changes += ir_opt_copy_propagate(symbol->func);
			break;

		case PASS_CSE:
			changes += ir_opt_cse(symbol->func);
			break;

		case PASS_SINGLE:
			changes += ir_opt_single_copies(symbol->func);
			break;

		case PASS_THREAD:
			changes += ir_opt_thread_constant(symbol->func);
			break;

		case PASS_RELEASE:
			changes += ir_opt_release_slots(symbol->func);
			break;

		default:
			changes += ir_opt_dead_code(symbol->func);
			break;
		}
	}

	/* How many changes the pass made. */
	return changes;
}

/*
 * Checks that the module still verifies.
 */
static void
verify_fixture(
	struct fixture *fixture)
{
	int verified;

	/* The module must satisfy the IR rules after any pass. */
	verified = ir_verify(&fixture->module, &fixture->diag);
	CHECK_I64(verified, 0);
	if (verified != 0)
		show_log(fixture->log);
}

/*
 * Prints the function name into out as text.
 */
static void
print_function(
	struct fixture *fixture,
	const char *name,
	struct zc_buf *out)
{
	struct ir_func *func;

	/* The text of the function, then a NUL that is not part of the length. */
	zc_buf_init(out);
	func = test_func(fixture, name);
	if (func != NULL)
		ir_print_func(&fixture->module, func, out);

	zc_buf_putc(out, 0);
	out->length--;
}

/*
 * Returns the first instruction that sets vreg, or NULL.
 */
static const struct ir_inst *
find_def(
	const struct ir_func *func,
	ir_vreg vreg)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;

	/* Looks through every instruction in order. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->result == vreg)
				return inst;
		}
	}

	/* No instruction sets it. */
	return NULL;
}

/*
 * Counts the instructions of one operation in a function.
 */
static unsigned
count_op(
	const struct ir_func *func,
	enum ir_op op)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned count;

	count = 0;

	/* Looks through every instruction in order. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op == op)
				count++;
		}
	}

	/* How many were found. */
	return count;
}

/*
 * Counts all the instructions of a function.
 */
static unsigned
count_all(
	const struct ir_func *func)
{
	uint32_t block_count;
	uint32_t block_number;
	unsigned count;

	count = 0;

	/* Adds up the blocks' sizes. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		count += ir_inst_count(ir_block_at(func, block_number));

	/* The total. */
	return count;
}

/*
 * Runs main of the fixture with the default options; returns 0 when it started.
 */
static int
run_module(
	struct fixture *fixture,
	struct ir_interp_result *result)
{
	struct ir_interp_options options;
	int ran;

	/* Starts with an empty result, which is safe to free whatever happens next. */
	memset(result, 0, sizeof(*result));
	zc_buf_init(&result->output);
	result->status = IR_INTERP_TRAP;

	/* Runs the module's main. */
	ir_interp_options_init(&options);
	ran = ir_interp_run(&fixture->module, &options, result);
	CHECK_I64(ran, 0);
	if (ran != 0)
		show_log(fixture->log);

	/* Whether the run started. */
	return ran;
}

/*
 * Copies the part of an interpreter message before " at " (the reason of a trap or limit, without the place, which can change when instructions move).
 */
static void
reason_of(
	const char *message,
	char *reason,
	size_t size)
{
	const char *place;
	size_t length;

	/* Takes the whole message, or the part before the place. */
	length = strlen(message);
	place = strstr(message, " at ");
	if (place != NULL)
		length = (size_t)(place - message);

	if (length >= size)
		length = size - 1;

	memcpy(reason, message, length);
	reason[length] = '\0';
}

/*
 * Checks that two runs ended the same way with the same output.
 */
static void
expect_same_result(
	const char *label,
	const struct ir_interp_result *before,
	const struct ir_interp_result *after)
{
	char before_reason[160];
	char after_reason[160];
	unsigned long failures;

	failures = check_failures;

	/* How the runs ended. */
	CHECK_I64(after->status, before->status);
	if (before->status == IR_INTERP_EXIT)
		CHECK_I64(after->exit_code, before->exit_code);

	/* What they wrote. */
	CHECK_U64(after->output.length, before->output.length);
	if (after->output.length == before->output.length && before->output.length != 0)
		CHECK_MEM(after->output.data, before->output.data, before->output.length);

	/* A trap or a limit gives the same reason. */
	if (before->status == IR_INTERP_TRAP || before->status == IR_INTERP_LIMIT) {
		reason_of(before->message, before_reason, sizeof(before_reason));
		reason_of(after->message, after_reason, sizeof(after_reason));
		CHECK_STR(after_reason, before_reason);
	}

	if (check_failures != failures)
		printf("  case: %s\n  before: %s\n  after: %s\n", label, before->message, after->message);
}

/*
 * Runs a program before and after a pass, checks that the module still verifies and that the run is the same, and that the program exits with expected_exit (or traps, when expected_exit is -1); returns the changes the pass reported.
 */
static unsigned
expect_pass_keeps_meaning(
	const char *label,
	const char *text,
	int pass,
	int expected_exit)
{
	struct fixture before;
	struct fixture after;
	struct ir_interp_result before_result;
	struct ir_interp_result after_result;
	unsigned changes;
	int opened;
	int ran;

	changes = 0;

	/* Runs the program as written. */
	opened = fixture_open(&before, &zc_target_x86_64, text, 1);
	if (opened != 0) {
		fixture_close(&before);
		return 0;
	}

	ran = run_module(&before, &before_result);
	if (ran != 0) {
		fixture_close(&before);
		return 0;
	}

	if (expected_exit >= 0) {
		CHECK_I64(before_result.status, IR_INTERP_EXIT);
		CHECK_I64(before_result.exit_code, expected_exit);
	} else {
		CHECK_I64(before_result.status, IR_INTERP_TRAP);
	}

	/* Runs it again after the pass. */
	opened = fixture_open(&after, &zc_target_x86_64, text, 1);
	if (opened == 0) {
		changes = run_pass(&after, pass);
		verify_fixture(&after);
		ran = run_module(&after, &after_result);
		if (ran == 0) {
			expect_same_result(label, &before_result, &after_result);
			ir_interp_result_free(&after_result);
		}
	}

	fixture_close(&after);
	ir_interp_result_free(&before_result);
	fixture_close(&before);

	/* How many changes the pass made. */
	return changes;
}

/*
 * Checks that running a pass on text turns the function $f into exactly the expected text.
 */
static void
expect_function_text(
	const char *label,
	const char *text,
	int pass,
	const char *expected)
{
	struct fixture fixture;
	struct zc_buf printed;
	int opened;

	/* Reads the program, runs the pass and prints the function. */
	opened = fixture_open(&fixture, &zc_target_x86_64, text, 1);
	if (opened != 0) {
		fixture_close(&fixture);
		return;
	}

	run_pass(&fixture, pass);
	verify_fixture(&fixture);
	print_function(&fixture, "f", &printed);
	CHECK_STR(text_of(&printed), expected);
	if (strcmp(text_of(&printed), expected) != 0)
		printf("  case: %s\n  got:\n%s\n", label, text_of(&printed));

	zc_buf_free(&printed);
	fixture_close(&fixture);
}

/*
 * Checks that running a pass on text turns the function $f into exactly the expected text, and that the pass reports expected_changes changes.
 */
static void
expect_pass_result(
	const char *label,
	const char *text,
	int pass,
	const char *expected,
	unsigned expected_changes)
{
	struct fixture fixture;
	struct zc_buf printed;
	unsigned changes;
	int opened;

	/* Reads the program, runs the pass and prints the function. */
	opened = fixture_open(&fixture, &zc_target_x86_64, text, 1);
	if (opened != 0) {
		fixture_close(&fixture);
		return;
	}

	changes = run_pass(&fixture, pass);
	verify_fixture(&fixture);
	print_function(&fixture, "f", &printed);
	CHECK_STR(text_of(&printed), expected);
	CHECK_U64(changes, expected_changes);
	if (strcmp(text_of(&printed), expected) != 0 || changes != expected_changes)
		printf("  case: %s\n  changes: %u\n  got:\n%s\n", label, changes, text_of(&printed));

	zc_buf_free(&printed);
	fixture_close(&fixture);
}

/* Checks simplify unreachable. */
static void
test_simplify_unreachable(void)
{
	/* b1 and b3 have no way in: both go, b2 becomes b1, and the entry branches to a block that is then merged. */
	expect_function_text("unreachable pair",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  br b2\n"
	    "b1:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  ret v2\n"
	    "b2:\n"
	    "  ret v1\n"
	    "b3:\n"
	    "  br b1\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  ret v1\n"
	    "}\n");

	/* A removed block in the middle: the later blocks are renumbered and every target follows them. */
	expect_function_text("middle block",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b2, b3\n"
	    "b1:\n"
	    "  ret 0\n"
	    "b2:\n"
	    "  ret 2\n"
	    "b3:\n"
	    "  ret 3\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  ret 2\n"
	    "b2:\n"
	    "  ret 3\n"
	    "}\n");

	/* Two unreachable blocks that branch to each other are removed together, and a switch keeps the blocks it names. */
	expect_function_text("unreachable ring and switch",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  switch.i32 v1 [1: b3, 2: b5] default b4\n"
	    "b1:\n"
	    "  br b2\n"
	    "b2:\n"
	    "  br b1\n"
	    "b3:\n"
	    "  ret 10\n"
	    "b4:\n"
	    "  ret 20\n"
	    "b5:\n"
	    "  ret 30\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  switch.i32 v1 [1: b1, 2: b3] default b2\n"
	    "b1:\n"
	    "  ret 10\n"
	    "b2:\n"
	    "  ret 20\n"
	    "b3:\n"
	    "  ret 30\n"
	    "}\n");

	/* A function whose blocks are all reachable is left alone, and the pass reports no change. */
	CHECK_U64(expect_pass_keeps_meaning("nothing to remove",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 3\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  ret 4\n"
	    "b2:\n"
	    "  ret 5\n"
	    "}\n",
	    PASS_CFG, 4), 0);

	/* The removed blocks are counted. */
	CHECK_U64(expect_pass_keeps_meaning("counted",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  ret 9\n"
	    "b1:\n"
	    "  ret 1\n"
	    "b2:\n"
	    "  ret 2\n"
	    "}\n",
	    PASS_CFG, 9), 2);
}

/* Checks simplify const branch. */
static void
test_simplify_const_branch(void)
{
	/* A true constant picks the first block; the other arm becomes unreachable and the rest merges. */
	expect_function_text("cbr 1",
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  cbr 1, b1, b2\n"
	    "b1:\n"
	    "  ret 10\n"
	    "b2:\n"
	    "  ret 20\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  ret 10\n"
	    "}\n");

	/* Zero picks the second block, and only the low 32 bits of the condition count. */
	expect_function_text("cbr 0",
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  cbr 0, b1, b2\n"
	    "b1:\n"
	    "  ret 10\n"
	    "b2:\n"
	    "  ret 20\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  ret 20\n"
	    "}\n");

	expect_function_text("cbr 0x100000000",
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  cbr 0x100000000, b1, b2\n"
	    "b1:\n"
	    "  ret 10\n"
	    "b2:\n"
	    "  ret 20\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  ret 20\n"
	    "}\n");

	/* Both arms to one block: the condition is not needed. */
	expect_function_text("cbr same",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b1\n"
	    "b1:\n"
	    "  ret 7\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  ret 7\n"
	    "}\n");

	/* A switch on a constant takes the matching case. */
	expect_function_text("switch hit",
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  switch.i32 6 [5: b1, 6: b2, 7: b3] default b4\n"
	    "b1:\n"
	    "  ret 1\n"
	    "b2:\n"
	    "  ret 2\n"
	    "b3:\n"
	    "  ret 3\n"
	    "b4:\n"
	    "  ret 4\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  ret 2\n"
	    "}\n");

	expect_function_text("switch default",
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  switch.i32 9 [5: b1, 6: b2] default b3\n"
	    "b1:\n"
	    "  ret 1\n"
	    "b2:\n"
	    "  ret 2\n"
	    "b3:\n"
	    "  ret 3\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  ret 3\n"
	    "}\n");

	/* The value is read at the switch's width: -1 is 255 at 8 bits. */
	expect_function_text("switch narrow",
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  switch.i8 -1 [1: b2, 255: b1] default b3\n"
	    "b1:\n"
	    "  ret 1\n"
	    "b2:\n"
	    "  ret 2\n"
	    "b3:\n"
	    "  ret 3\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  ret 1\n"
	    "}\n");

	/* A condition that is a register is not a constant to this pass, so the branch stays. */
	expect_function_text("cbr register",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  ret 1\n"
	    "b2:\n"
	    "  ret 2\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  ret 1\n"
	    "b2:\n"
	    "  ret 2\n"
	    "}\n");

	/* The whole pipeline turns a comparison of two constants into a straight line, and the program still exits with the right code. */
	expect_pass_keeps_meaning("folded branch",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 3\n"
	    "  v2 = icmp.slt.i32 v1, 5\n"
	    "  cbr v2, b1, b2\n"
	    "b1:\n"
	    "  ret 11\n"
	    "b2:\n"
	    "  ret 22\n"
	    "}\n",
	    PASS_ALL, 11);
}

/* Checks simplify thread and merge. */
static void
test_simplify_thread_and_merge(void)
{
	/* Empty blocks between a branch and its real target are skipped, so both arms reach the same block and the branch goes. */
	expect_function_text("thread chain",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  br b3\n"
	    "b2:\n"
	    "  br b3\n"
	    "b3:\n"
	    "  br b4\n"
	    "b4:\n"
	    "  ret 7\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  ret 7\n"
	    "}\n");

	/* A block that two branches reach is not merged into either. */
	expect_function_text("join stays",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  br b3\n"
	    "b2:\n"
	    "  v2 = add.i32 v1, 2\n"
	    "  br b3\n"
	    "b3:\n"
	    "  ret v2\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  br b3\n"
	    "b2:\n"
	    "  v2 = add.i32 v1, 2\n"
	    "  br b3\n"
	    "b3:\n"
	    "  ret v2\n"
	    "}\n");

	/* A straight line of three blocks becomes one, instructions in order. */
	expect_function_text("merge line",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = mul.i32 v2, 2\n"
	    "  br b2\n"
	    "b2:\n"
	    "  v4 = sub.i32 v3, 3\n"
	    "  ret v4\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  v3 = mul.i32 v2, 2\n"
	    "  v4 = sub.i32 v3, 3\n"
	    "  ret v4\n"
	    "}\n");

	/* A loop header has two ways in and stays; the empty block before the exit is threaded and removed. */
	expect_function_text("loop header",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v2 = icmp.slt.i32 v1, 10\n"
	    "  cbr v2, b2, b3\n"
	    "b2:\n"
	    "  v1 = add.i32 v1, 1\n"
	    "  br b1\n"
	    "b3:\n"
	    "  br b4\n"
	    "b4:\n"
	    "  ret v1\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v2 = icmp.slt.i32 v1, 10\n"
	    "  cbr v2, b2, b3\n"
	    "b2:\n"
	    "  v1 = add.i32 v1, 1\n"
	    "  br b1\n"
	    "b3:\n"
	    "  ret v1\n"
	    "}\n");

	/* An endless loop of two empty blocks: the branch to the ring goes round it, the ring becomes one block that branches to itself, and the pass ends. */
	expect_function_text("empty ring",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b3\n"
	    "b1:\n"
	    "  br b2\n"
	    "b2:\n"
	    "  br b1\n"
	    "b3:\n"
	    "  ret 1\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  br b1\n"
	    "b2:\n"
	    "  ret 1\n"
	    "}\n");

	/* The entry block stays the entry when something branches back to it. */
	expect_function_text("entry loop",
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  br b1\n"
	    "b1:\n"
	    "  br b0\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  br b0\n"
	    "}\n");

	/* A block that branches to itself has two ways in and is not merged into the entry. */
	expect_function_text("self loop",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  br b1\n"
	    "b1:\n"
	    "  cbr v1, b1, b2\n"
	    "b2:\n"
	    "  ret 0\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  br b1\n"
	    "b1:\n"
	    "  cbr v1, b1, b2\n"
	    "b2:\n"
	    "  ret 0\n"
	    "}\n");

	/* A block that branches back to the entry has the entry as its only way in, and still does not absorb it. */
	expect_function_text("loop back to entry",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v1 = sub.i32 v1, 1\n"
	    "  br b0\n"
	    "b2:\n"
	    "  ret v2\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v1 = sub.i32 v1, 1\n"
	    "  br b0\n"
	    "b2:\n"
	    "  ret v2\n"
	    "}\n");

	/* An entry that only branches is not threaded past (it stays the entry), though the block after it is merged into it. */
	expect_function_text("branching entry",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v2 = icmp.slt.i32 v1, 5\n"
	    "  cbr v2, b0, b2\n"
	    "b2:\n"
	    "  ret v1\n"
	    "}\n",
	    PASS_CFG,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = icmp.slt.i32 v1, 5\n"
	    "  cbr v2, b0, b1\n"
	    "b1:\n"
	    "  ret v1\n"
	    "}\n");

	/* A program whose control flow is simplified still runs the same: a loop that sums 0..9 through threaded and merged blocks. */
	CHECK(expect_pass_keeps_meaning("sum loop",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 0\n"
	    "  v2 = const.i32 0\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = icmp.slt.i32 v1, 10\n"
	    "  cbr v3, b2, b5\n"
	    "b2:\n"
	    "  br b3\n"
	    "b3:\n"
	    "  v2 = add.i32 v2, v1\n"
	    "  v1 = add.i32 v1, 1\n"
	    "  br b4\n"
	    "b4:\n"
	    "  br b1\n"
	    "b5:\n"
	    "  ret v2\n"
	    "}\n",
	    PASS_CFG, 45) > 0);
}

/* Checks promote basic. */
static void
test_promote_basic(void)
{
	struct fixture fixture;
	struct ir_func *func;
	const struct ir_inst *first;
	struct zc_buf printed;
	char text[TEXT_SIZE];
	unsigned changes;
	int opened;

	/* One slot used as a variable: loads and stores of it become copies of a new register, which starts at 0. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global () -> i32 {\n"
	    "  slot s0 size 4 align 4 local \"i\"\n"
	    "b0:\n"
	    "  v1 = slotaddr s0\n"
	    "  store.i32 [v1+0], 5 align 4\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  v3 = add.i32 v2, 1\n"
	    "  store.i32 [v1+0], v3 align 4\n"
	    "  v4 = load.i32 [v1+0] align 4\n"
	    "  ret v4\n"
	    "}\n", 1);
	if (opened == 0) {
		changes = run_pass(&fixture, PASS_PROMOTE);
		CHECK_U64(changes, 1);
		verify_fixture(&fixture);
		print_function(&fixture, "f", &printed);
		CHECK_STR(text_of(&printed),
		    "func $f global () -> i32 {\n"
		    "  slot s0 size 4 align 4 local \"i\"\n"
		    "b0:\n"
		    "  v5 = const.i32 0\n"
		    "  v1 = slotaddr s0\n"
		    "  v5 = copy.i32 5\n"
		    "  v2 = copy.i32 v5\n"
		    "  v3 = add.i32 v2, 1\n"
		    "  v5 = copy.i32 v3\n"
		    "  v4 = copy.i32 v5\n"
		    "  ret v4\n"
		    "}\n");
		if (strstr(text_of(&printed), "v5 = const.i32 0") == NULL)
			printf("  got:\n%s\n", text_of(&printed));

		zc_buf_free(&printed);
	}

	fixture_close(&fixture);

	/* A slot that is only loaded (never stored): the register still gets its value at the entry, so the function verifies (a use needs a definition). */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global () -> i32 {\n"
	    "  slot s0 size 4 align 4 local \"u\"\n"
	    "b0:\n"
	    "  v1 = slotaddr s0\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  ret v2\n"
	    "}\n", 1);
	if (opened == 0) {
		changes = run_pass(&fixture, PASS_PROMOTE);
		CHECK_U64(changes, 1);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			CHECK_U64(count_op(func, IR_LOAD), 0);
			first = ir_inst_at(ir_block_at(func, 0), 0);
			CHECK_I64(first->op, IR_CONST);
			CHECK_I64(first->type, IR_I32);
			CHECK_U64(first->imm_low, 0);
			CHECK_U64(first->result, 3);
		}
	}

	fixture_close(&fixture);

	/* Slots of different types in one function, a floating one and a narrow one, each promoted to a register of its type. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global () -> i32 {\n"
	    "  slot s0 size 8 align 8 local \"d\"\n"
	    "  slot s1 size 1 align 1 local \"c\"\n"
	    "b0:\n"
	    "  v1 = slotaddr s0\n"
	    "  v2 = const.f64 0x4008000000000000\n"
	    "  store.f64 [v1+0], v2 align 8\n"
	    "  v3 = load.f64 [v1+0] align 8\n"
	    "  v4 = slotaddr s1\n"
	    "  store.i8 [v4+0], 200 align 1\n"
	    "  v5 = load.i8 [v4+0] align 1\n"
	    "  v6 = zext.i32.i8 v5\n"
	    "  ret v6\n"
	    "}\n", 1);
	if (opened == 0) {
		changes = run_pass(&fixture, PASS_PROMOTE);
		CHECK_U64(changes, 2);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			CHECK_U64(count_op(func, IR_LOAD), 0);
			CHECK_U64(count_op(func, IR_STORE), 0);
			CHECK_U64(count_op(func, IR_CONST), 3);
			CHECK_I64(ir_vreg_type(func, 7), IR_F64);
			CHECK_I64(ir_vreg_type(func, 8), IR_I8);
		}
	}

	fixture_close(&fixture);

	/* A slot used across blocks in a loop; the program still sums 0..9 to 45. */
	sprintf(text,
	    "%s%s",
	    "func $main global () -> i32 {\n"
	    "  slot s0 size 4 align 4 local \"i\"\n"
	    "  slot s1 size 4 align 4 local \"sum\"\n"
	    "b0:\n"
	    "  v1 = slotaddr s0\n"
	    "  v2 = slotaddr s1\n"
	    "  store.i32 [v1+0], 0 align 4\n"
	    "  store.i32 [v2+0], 0 align 4\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  v4 = icmp.slt.i32 v3, 10\n"
	    "  cbr v4, b2, b3\n",
	    "b2:\n"
	    "  v5 = load.i32 [v2+0] align 4\n"
	    "  v6 = add.i32 v5, v3\n"
	    "  store.i32 [v2+0], v6 align 4\n"
	    "  v7 = add.i32 v3, 1\n"
	    "  store.i32 [v1+0], v7 align 4\n"
	    "  br b1\n"
	    "b3:\n"
	    "  v8 = load.i32 [v2+0] align 4\n"
	    "  ret v8\n"
	    "}\n");
	CHECK_U64(expect_pass_keeps_meaning("promoted loop", text, PASS_PROMOTE, 45), 2);

	/* Several slotaddr instructions of the same slot (one per use, as the front end emits them) all count as the one slot. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global () -> i32 {\n"
	    "  slot s0 size 4 align 4 local \"i\"\n"
	    "b0:\n"
	    "  v1 = slotaddr s0\n"
	    "  store.i32 [v1+0], 8 align 4\n"
	    "  v2 = slotaddr s0\n"
	    "  v3 = load.i32 [v2+0] align 4\n"
	    "  ret v3\n"
	    "}\n", 1);
	if (opened == 0) {
		changes = run_pass(&fixture, PASS_PROMOTE);
		CHECK_U64(changes, 1);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			CHECK_U64(count_op(func, IR_LOAD), 0);
			CHECK_U64(count_op(func, IR_STORE), 0);
		}
	}

	fixture_close(&fixture);
}

/* Checks promote rejects. */
static void
test_promote_rejects(void)
{
	static const char *const bodies[] = {
		/* The address is passed to a call. */
		"  slot s0 size 4 align 4 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  store.i32 [v1+0], 1 align 4\n"
		"  call.void $g(i64 v1)\n"
		"  ret 0\n",
		/* The address itself is stored. */
		"  slot s0 size 8 align 8 local\n"
		"  slot s1 size 8 align 8 taken\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  v2 = slotaddr s1\n"
		"  store.i64 [v2+0], v1 align 8\n"
		"  v3 = load.i64 [v1+0] align 8\n"
		"  ret 0\n",
		/* The address is used in arithmetic. */
		"  slot s0 size 8 align 8 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  v2 = add.i64 v1, 4\n"
		"  v3 = load.i32 [v2+0] align 4\n"
		"  ret 0\n",
		/* A load and a store of different types. */
		"  slot s0 size 8 align 8 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  store.i64 [v1+0], 1 align 8\n"
		"  v2 = load.i32 [v1+0] align 4\n"
		"  ret v2\n",
		/* A load of a different width of the same kind. */
		"  slot s0 size 4 align 4 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  store.i32 [v1+0], 1 align 4\n"
		"  v2 = load.i8 [v1+0] align 1\n"
		"  v3 = zext.i32.i8 v2\n"
		"  ret v3\n",
		/* An offset that is not 0. */
		"  slot s0 size 8 align 8 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  store.i32 [v1+4], 1 align 4\n"
		"  v2 = load.i32 [v1+4] align 4\n"
		"  ret v2\n",
		/* A volatile store. */
		"  slot s0 size 4 align 4 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  store.i32 [v1+0], 1 align 4 !volatile\n"
		"  v2 = load.i32 [v1+0] align 4\n"
		"  ret v2\n",
		/* A volatile load. */
		"  slot s0 size 4 align 4 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  store.i32 [v1+0], 1 align 4\n"
		"  v2 = load.i32 [v1+0] align 4 !volatile\n"
		"  ret v2\n",
		/* The front end said the address escapes. */
		"  slot s0 size 4 align 4 taken\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  store.i32 [v1+0], 1 align 4\n"
		"  v2 = load.i32 [v1+0] align 4\n"
		"  ret v2\n",
		/* One of two registers that hold the slot's address escapes. */
		"  slot s0 size 4 align 4 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  v2 = slotaddr s0\n"
		"  store.i32 [v1+0], 1 align 4\n"
		"  v3 = load.i32 [v2+0] align 4\n"
		"  call.void $g(i64 v2)\n"
		"  ret v3\n",
		/* A register that holds the address is also assigned something else. */
		"  slot s0 size 4 align 4 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  store.i32 [v1+0], 1 align 4\n"
		"  v1 = const.i64 0\n"
		"  v2 = load.i32 [v1+0] align 4\n"
		"  ret v2\n",
		/* The address is the operand of an atomic access. */
		"  slot s0 size 4 align 4 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  v2 = atomic.load.i32 [v1] seq_cst\n"
		"  ret v2\n",
		/* The address is the destination of a copy. */
		"  slot s0 size 8 align 8 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  v2 = globaladdr $d\n"
		"  memcpy [v1], [v2] size 8 align 8\n"
		"  v3 = load.i64 [v1+0] align 8\n"
		"  ret 0\n",
		/* The address is the result address of an aggregate return. */
		"  slot s0 size 8 align 8 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  call.blk $h() ret A0 [v1]\n"
		"  v2 = load.i64 [v1+0] align 8\n"
		"  ret 0\n",
		/* A slot that is never accessed has nothing to promote. */
		"  slot s0 size 4 align 4 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  ret 0\n"
	};
	struct fixture fixture;
	struct zc_buf before;
	struct zc_buf after;
	char text[TEXT_SIZE];
	unsigned index;
	unsigned changes;
	int opened;

	/* Each program is read without verification (some break the rule that a slot whose address escapes is marked as taken, which is exactly what the pass must not rely on), promoted, and must come out the same. */
	for (index = 0;
	     index < sizeof(bodies) / sizeof(bodies[0]);
	     index++) {
		sprintf(text,
		    "declare func $g\n"
		    "declare func $h\n"
		    "object $d size 8 align 8 local zero\n"
		    "agg A0 size 8 align 8 leaves 0:i64\n"
		    "func $f global () -> i32 {\n%s}\n", bodies[index]);
		opened = fixture_open(&fixture, &zc_target_x86_64, text, 0);
		if (opened == 0) {
			print_function(&fixture, "f", &before);
			changes = run_pass(&fixture, PASS_PROMOTE);
			print_function(&fixture, "f", &after);
			CHECK_U64(changes, 0);
			CHECK_STR(text_of(&after), text_of(&before));
			if (changes != 0)
				printf("  case %u:\n%s\n", index, text);

			zc_buf_free(&before);
			zc_buf_free(&after);
		}

		fixture_close(&fixture);
	}
}

/* Checks that promoting many slots produces the reverse-order entry constants and preserves rejections. */
static void
test_promote_many(void)
{
	struct fixture fixture;
	struct ir_func *func;
	struct ir_block *entry;
	const struct ir_inst *inst;
	struct zc_buf text;
	uint32_t i;
	uint32_t slot_count;
	unsigned changes;
	int opened;

	slot_count = 2000;
	zc_buf_init(&text);
	zc_buf_puts(&text, "func $f global () -> i32 {\n");
	for (i = 0; i < slot_count; i++) {
		if (i == 1000)
			zc_buf_printf(&text, "  slot s%u size 4 align 4 taken\n", i);
		else
			zc_buf_printf(&text, "  slot s%u size 4 align 4 local\n", i);
	}
	zc_buf_puts(&text, "b0:\n");
	for (i = 0; i < slot_count; i++) {
		zc_buf_printf(&text, "  v%u = slotaddr s%u\n", i * 2U + 1U, i);
		zc_buf_printf(&text, "  store.i32 [v%u+0], %u align 4\n", i * 2U + 1U, i);
		zc_buf_printf(&text, "  v%u = load.i32 [v%u+0] align 4\n", i * 2U + 2U, i * 2U + 1U);
	}
	zc_buf_printf(&text, "  ret v%u\n}\n", slot_count * 2U);
	zc_buf_putc(&text, '\0');

	opened = fixture_open(&fixture, &zc_target_x86_64, text_of(&text), 1);
	zc_buf_free(&text);
	if (opened == 0) {
		func = test_func(&fixture, "f");
		if (func != NULL) {
			entry = ir_block_at(func, 0);
			ir_inst_at(entry, 0)->loc.line = 777;
		}
		changes = run_pass(&fixture, PASS_PROMOTE);
		CHECK_U64(changes, slot_count - 1);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			CHECK_U64(count_op(func, IR_LOAD), 1);
			CHECK_U64(count_op(func, IR_STORE), 1);
			entry = ir_block_at(func, 0);
			inst = ir_inst_at(entry, 0);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->result, slot_count * 2U + slot_count - 1U);
			CHECK_U64(inst->loc.line, 777);
			inst = ir_inst_at(entry, slot_count - 2U);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->result, slot_count * 2U + 1U);
			CHECK_U64(inst->loc.line, 777);
		}
	}

	fixture_close(&fixture);
}

/*
 * Folds the program of one row and checks that the operation became the expected constant.
 */
static void
check_int_row(
	const struct int_row *row)
{
	struct fixture fixture;
	struct ir_func *func;
	const struct ir_inst *inst;
	char text[TEXT_SIZE];
	int opened;

	/* A function that sets two constants and applies the operation to them; the result register is v3. */
	sprintf(text,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.%s 0x%lx\n"
	    "  v2 = const.%s 0x%lx\n"
	    "  v3 = %s.%s v1, v2\n"
	    "  ret 0\n"
	    "}\n",
	    row->type, row->left, row->type, row->right, row->op, row->type);
	opened = fixture_open(&fixture, &zc_target_x86_64, text, 1);
	if (opened == 0) {
		run_pass(&fixture, PASS_FOLD);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			inst = find_def(func, 3);
			CHECK(inst != NULL);
			if (inst != NULL) {
				CHECK_I64(inst->op, IR_CONST);
				CHECK_U64(inst->imm_low, row->expected);
				if (inst->op != IR_CONST || inst->imm_low != (uint64_t)row->expected)
					printf("  row: %s.%s 0x%lx, 0x%lx\n", row->op, row->type, row->left, row->right);
			}
		}
	}

	fixture_close(&fixture);
}

/* Checks fold int. */
static void
test_fold_int(void)
{
	static const struct int_row binary_rows[] = {
		/* 8 bits: wrap-around, signs and the shifts. */
		{ "add", "i8", 0x7f, 0x01, 0x80 },
		{ "add", "i8", 0xff, 0x01, 0x00 },
		{ "sub", "i8", 0x00, 0x01, 0xff },
		{ "mul", "i8", 0x10, 0x10, 0x00 },
		{ "mul", "i8", 0xff, 0xff, 0x01 },
		{ "sdiv", "i8", 0xf6, 0x03, 0xfd },
		{ "udiv", "i8", 0xff, 0x02, 0x7f },
		{ "srem", "i8", 0xf6, 0x03, 0xff },
		{ "urem", "i8", 0xff, 0x07, 0x03 },
		{ "and", "i8", 0xf0, 0x3c, 0x30 },
		{ "or", "i8", 0xf0, 0x0f, 0xff },
		{ "xor", "i8", 0xff, 0x0f, 0xf0 },
		{ "shl", "i8", 0x81, 0x01, 0x02 },
		{ "shl", "i8", 0x01, 0x07, 0x80 },
		{ "lshr", "i8", 0x81, 0x01, 0x40 },
		{ "ashr", "i8", 0x81, 0x01, 0xc0 },
		/* 16 bits. */
		{ "add", "i16", 0x7fff, 0x0001, 0x8000 },
		{ "sub", "i16", 0x0000, 0x0001, 0xffff },
		{ "mul", "i16", 0x0100, 0x0100, 0x0000 },
		{ "sdiv", "i16", 0x8000, 0x0002, 0xc000 },
		{ "udiv", "i16", 0xffff, 0x0100, 0x00ff },
		{ "srem", "i16", 0xfff9, 0x0004, 0xfffd },
		{ "ashr", "i16", 0x8000, 0x000f, 0xffff },
		{ "lshr", "i16", 0x8000, 0x000f, 0x0001 },
		/* 32 bits. */
		{ "add", "i32", 0xfffffffful, 0x00000001ul, 0x00000000ul },
		{ "sub", "i32", 0x80000000ul, 0x00000001ul, 0x7ffffffful },
		{ "mul", "i32", 0x00010000ul, 0x00010000ul, 0x00000000ul },
		{ "mul", "i32", 0xfffffffful, 0xfffffffful, 0x00000001ul },
		{ "sdiv", "i32", 0xfffffff6ul, 0x00000003ul, 0xfffffffdul },
		{ "udiv", "i32", 0xfffffff6ul, 0x00000003ul, 0x55555552ul },
		{ "srem", "i32", 0xfffffff6ul, 0x00000003ul, 0xfffffffful },
		{ "urem", "i32", 0xfffffff6ul, 0x00000003ul, 0x00000000ul },
		{ "shl", "i32", 0x00000001ul, 0x0000001ful, 0x80000000ul },
		{ "ashr", "i32", 0x80000000ul, 0x0000001ful, 0xfffffffful },
		{ "lshr", "i32", 0x80000000ul, 0x0000001ful, 0x00000001ul },
		{ "xor", "i32", 0xaaaaaaaaul, 0x55555555ul, 0xfffffffful },
		{ "and", "i32", 0xdeadbeeful, 0x0000fffful, 0x0000beeful },
		{ "or", "i32", 0xdead0000ul, 0x0000beeful, 0xdeadbeeful },
		/* 64 bits. */
		{ "add", "i64", 0xfffffffffffffffful, 0x1ul, 0x0ul },
		{ "sub", "i64", 0x0ul, 0x1ul, 0xfffffffffffffffful },
		{ "mul", "i64", 0x100000000ul, 0x100000000ul, 0x0ul },
		{ "mul", "i64", 0x1fffffffful, 0x3ul, 0x5fffffffdul },
		{ "sdiv", "i64", 0x8000000000000000ul, 0x2ul, 0xc000000000000000ul },
		{ "udiv", "i64", 0x8000000000000000ul, 0x2ul, 0x4000000000000000ul },
		{ "srem", "i64", 0xfffffffffffffff9ul, 0x4ul, 0xfffffffffffffffdul },
		{ "urem", "i64", 0xfffffffffffffffful, 0xaul, 0x5ul },
		{ "shl", "i64", 0x1ul, 0x3ful, 0x8000000000000000ul },
		{ "ashr", "i64", 0x8000000000000000ul, 0x3ful, 0xfffffffffffffffful },
		{ "lshr", "i64", 0x8000000000000000ul, 0x3ful, 0x1ul }
	};
	static const struct compare_row compare_rows[] = {
		/* 8 bits: 0xff is -1 as signed, 255 as unsigned. */
		{ "eq", "i8", 0xff, 0xff, 1 },
		{ "ne", "i8", 0xff, 0xff, 0 },
		{ "slt", "i8", 0xff, 0x01, 1 },
		{ "ult", "i8", 0xff, 0x01, 0 },
		{ "sgt", "i8", 0xff, 0x01, 0 },
		{ "ugt", "i8", 0xff, 0x01, 1 },
		{ "sle", "i8", 0x80, 0x7f, 1 },
		{ "ule", "i8", 0x80, 0x7f, 0 },
		{ "sge", "i8", 0x7f, 0x7f, 1 },
		{ "uge", "i8", 0x7e, 0x7f, 0 },
		/* 32 bits. */
		{ "slt", "i32", 0x80000000ul, 0x7ffffffful, 1 },
		{ "ult", "i32", 0x80000000ul, 0x7ffffffful, 0 },
		{ "uge", "i32", 0x80000000ul, 0x7ffffffful, 1 },
		{ "eq", "i32", 0x12345678ul, 0x12345678ul, 1 },
		/* 64 bits. */
		{ "slt", "i64", 0xfffffffffffffffful, 0x0ul, 1 },
		{ "ugt", "i64", 0xfffffffffffffffful, 0x0ul, 1 },
		{ "sge", "i64", 0x8000000000000000ul, 0x7ffffffffffffffful, 0 },
		{ "ne", "i64", 0x1ul, 0x100000001ul, 1 }
	};
	static const struct convert_row convert_rows[] = {
		{ "sext", "i32", "i8", 0x80, 0xffffff80ul },
		{ "sext", "i32", "i8", 0x7f, 0x7ful },
		{ "sext", "i16", "i8", 0xff, 0xfffful },
		{ "sext", "i64", "i32", 0x7ffffffful, 0x7ffffffful },
		{ "sext", "i64", "i16", 0x8000, 0xffffffffffff8000ul },
		{ "zext", "i32", "i8", 0xff, 0xfful },
		{ "zext", "i64", "i32", 0xfffffffful, 0xfffffffful },
		{ "trunc", "i8", "i32", 0x1234, 0x34 },
		{ "trunc", "i16", "i64", 0xdeadbeefcafeul, 0xcafe },
		{ "trunc", "i32", "i64", 0x1fffffffful, 0xfffffffful }
	};
	static const char *const unary_ops[] = { "neg", "not" };
	static const char *const unary_types[] = { "i8", "i32", "i32", "i16", "i64" };
	static const unsigned long unary_values[] = { 0x01, 0x80000000ul, 0x0ul, 0x00fful, 0x0ul };
	static const unsigned long neg_expected[] = { 0xff, 0x80000000ul, 0x0ul, 0xff01ul, 0x0ul };
	static const unsigned long not_expected[] = { 0xfe, 0x7ffffffful, 0xfffffffful, 0xff00ul, 0xfffffffffffffffful };
	struct fixture fixture;
	struct ir_func *func;
	const struct ir_inst *inst;
	char text[TEXT_SIZE];
	unsigned index;
	unsigned operation;
	int opened;

	/* The binary operations at the four widths, with the results worked out by hand. */
	for (index = 0;
	     index < sizeof(binary_rows) / sizeof(binary_rows[0]);
	     index++)
		check_int_row(&binary_rows[index]);

	/* The comparisons give an I32 0 or 1. */
	for (index = 0;
	     index < sizeof(compare_rows) / sizeof(compare_rows[0]);
	     index++) {
		sprintf(text,
		    "func $f global () -> i32 {\n"
		    "b0:\n"
		    "  v1 = const.%s 0x%lx\n"
		    "  v2 = const.%s 0x%lx\n"
		    "  v3 = icmp.%s.%s v1, v2\n"
		    "  ret 0\n"
		    "}\n",
		    compare_rows[index].type, compare_rows[index].left, compare_rows[index].type, compare_rows[index].right, compare_rows[index].cond, compare_rows[index].type);
		opened = fixture_open(&fixture, &zc_target_x86_64, text, 1);
		if (opened == 0) {
			run_pass(&fixture, PASS_FOLD);
			verify_fixture(&fixture);
			func = test_func(&fixture, "f");
			if (func != NULL) {
				inst = find_def(func, 3);
				CHECK(inst != NULL);
				if (inst != NULL) {
					CHECK_I64(inst->op, IR_CONST);
					CHECK_I64(inst->type, IR_I32);
					CHECK_U64(inst->imm_low, compare_rows[index].expected);
					if (inst->op != IR_CONST || inst->imm_low != (uint64_t)compare_rows[index].expected)
						printf("  row: %s.%s 0x%lx, 0x%lx\n", compare_rows[index].cond, compare_rows[index].type, compare_rows[index].left, compare_rows[index].right);
				}
			}
		}

		fixture_close(&fixture);
	}

	/* The conversions between integer widths. */
	for (index = 0;
	     index < sizeof(convert_rows) / sizeof(convert_rows[0]);
	     index++) {
		sprintf(text,
		    "func $f global () -> i32 {\n"
		    "b0:\n"
		    "  v1 = const.%s 0x%lx\n"
		    "  v2 = %s.%s.%s v1\n"
		    "  ret 0\n"
		    "}\n",
		    convert_rows[index].from, convert_rows[index].value, convert_rows[index].op, convert_rows[index].to, convert_rows[index].from);
		opened = fixture_open(&fixture, &zc_target_x86_64, text, 1);
		if (opened == 0) {
			run_pass(&fixture, PASS_FOLD);
			verify_fixture(&fixture);
			func = test_func(&fixture, "f");
			if (func != NULL) {
				inst = find_def(func, 2);
				CHECK(inst != NULL);
				if (inst != NULL) {
					CHECK_I64(inst->op, IR_CONST);
					CHECK_U64(inst->imm_low, convert_rows[index].expected);
					if (inst->op != IR_CONST || inst->imm_low != (uint64_t)convert_rows[index].expected)
						printf("  row: %s.%s.%s 0x%lx\n", convert_rows[index].op, convert_rows[index].to, convert_rows[index].from, convert_rows[index].value);
				}
			}
		}

		fixture_close(&fixture);
	}

	/* Negation and complement. */
	for (operation = 0;
	     operation < 2;
	     operation++) {
		for (index = 0;
		     index < sizeof(unary_values) / sizeof(unary_values[0]);
		     index++) {
			sprintf(text,
			    "func $f global () -> i32 {\n"
			    "b0:\n"
			    "  v1 = const.%s 0x%lx\n"
			    "  v2 = %s.%s v1\n"
			    "  ret 0\n"
			    "}\n",
			    unary_types[index], unary_values[index], unary_ops[operation], unary_types[index]);
			opened = fixture_open(&fixture, &zc_target_x86_64, text, 1);
			if (opened == 0) {
				run_pass(&fixture, PASS_FOLD);
				verify_fixture(&fixture);
				func = test_func(&fixture, "f");
				if (func != NULL) {
					inst = find_def(func, 2);
					CHECK(inst != NULL);
					if (inst != NULL) {
						CHECK_I64(inst->op, IR_CONST);
						if (operation == 0)
							CHECK_U64(inst->imm_low, neg_expected[index]);
						else
							CHECK_U64(inst->imm_low, not_expected[index]);
					}
				}
			}

			fixture_close(&fixture);
		}
	}

	/* Constants follow copies and reassignments inside a block: 5, then 5 + 1, then twice that is 12. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 5\n"
	    "  v2 = copy.i32 v1\n"
	    "  v1 = add.i32 v2, 1\n"
	    "  v3 = add.i32 v1, v1\n"
	    "  ret v3\n"
	    "}\n", 1);
	if (opened == 0) {
		run_pass(&fixture, PASS_FOLD);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			inst = find_def(func, 3);
			CHECK(inst != NULL);
			if (inst != NULL) {
				CHECK_I64(inst->op, IR_CONST);
				CHECK_U64(inst->imm_low, 12);
			}
		}
	}

	fixture_close(&fixture);

	/* A constant is not followed into another block, and a register assigned by a call is not a constant. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "declare func $g\n"
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 5\n"
	    "  v2 = const.i32 6\n"
	    "  v2 = call.i32 $g()\n"
	    "  v3 = add.i32 v2, 1\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v4 = add.i32 v1, v1\n"
	    "  ret v4\n"
	    "}\n", 1);
	if (opened == 0) {
		run_pass(&fixture, PASS_FOLD);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			inst = find_def(func, 3);
			CHECK(inst != NULL);
			if (inst != NULL)
				CHECK_I64(inst->op, IR_ADD);

			inst = find_def(func, 4);
			CHECK(inst != NULL);
			if (inst != NULL)
				CHECK_I64(inst->op, IR_ADD);
		}
	}

	fixture_close(&fixture);

	/* Known registers become immediates in the operands that take them, and not in an address or a return. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global (i64 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = const.i32 9\n"
	    "  v4 = const.i64 4096\n"
	    "  v5 = add.i32 v2, v3\n"
	    "  store.i32 [v4+0], v3 align 4\n"
	    "  v6 = icmp.slt.i32 v3, v2\n"
	    "  cbr v6, b1, b2\n"
	    "b1:\n"
	    "  ret v5\n"
	    "b2:\n"
	    "  ret v3\n"
	    "}\n", 1);
	if (opened == 0) {
		run_pass(&fixture, PASS_FOLD);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			/* v5 = add v2, 9; the store keeps its address register and takes 9 as the value. */
			inst = find_def(func, 5);
			CHECK(inst != NULL);
			if (inst != NULL) {
				CHECK_I64(inst->op, IR_ADD);
				CHECK_I64(inst->a[0].kind, IR_OPD_VREG);
				CHECK_I64(inst->a[1].kind, IR_OPD_IMM);
				CHECK_U64(inst->a[1].u.imm, 9);
			}

			inst = ir_inst_at(ir_block_at(func, 0), 3);
			CHECK_I64(inst->op, IR_STORE);
			CHECK_I64(inst->a[0].kind, IR_OPD_VREG);
			CHECK_I64(inst->a[1].kind, IR_OPD_IMM);
			CHECK_U64(inst->a[1].u.imm, 9);

			/* Less-than is not symmetric, so the constant stays on the left. */
			inst = find_def(func, 6);
			CHECK(inst != NULL);
			if (inst != NULL) {
				CHECK_I64(inst->op, IR_ICMP);
				CHECK_I64(inst->a[0].kind, IR_OPD_IMM);
				CHECK_I64(inst->a[1].kind, IR_OPD_VREG);
			}

			/* A return takes a register. */
			inst = ir_inst_at(ir_block_at(func, 2), 0);
			CHECK_I64(inst->op, IR_RET);
			CHECK_I64(inst->a[0].kind, IR_OPD_VREG);
		}
	}

	fixture_close(&fixture);
}

/* Checks fold keeps traps. */
static void
test_fold_keeps_traps(void)
{
	static const struct trap_case cases[] = {
		{ "sdiv by zero",
		  "  v1 = const.i32 7\n  v2 = const.i32 0\n  v3 = sdiv.i32 v1, v2\n  ret v3\n", IR_SDIV },
		{ "udiv by zero",
		  "  v1 = const.i32 7\n  v2 = const.i32 0\n  v3 = udiv.i32 v1, v2\n  ret v3\n", IR_UDIV },
		{ "srem by zero",
		  "  v1 = const.i64 7\n  v2 = const.i64 0\n  v3 = srem.i64 v1, v2\n  v4 = trunc.i32.i64 v3\n  ret v4\n", IR_SREM },
		{ "urem by zero",
		  "  v1 = const.i16 7\n  v2 = const.i16 0\n  v3 = urem.i16 v1, v2\n  v4 = zext.i32.i16 v3\n  ret v4\n", IR_UREM },
		{ "min / -1 at 32 bits",
		  "  v1 = const.i32 0x80000000\n  v2 = const.i32 0xffffffff\n  v3 = sdiv.i32 v1, v2\n  ret v3\n", IR_SDIV },
		{ "min % -1 at 32 bits",
		  "  v1 = const.i32 0x80000000\n  v2 = const.i32 0xffffffff\n  v3 = srem.i32 v1, v2\n  ret v3\n", IR_SREM },
		{ "min / -1 at 8 bits",
		  "  v1 = const.i8 0x80\n  v2 = const.i8 0xff\n  v3 = sdiv.i8 v1, v2\n  v4 = sext.i32.i8 v3\n  ret v4\n", IR_SDIV },
		{ "min / -1 at 64 bits",
		  "  v1 = const.i64 0x8000000000000000\n  v2 = const.i64 0xffffffffffffffff\n  v3 = sdiv.i64 v1, v2\n  v4 = trunc.i32.i64 v3\n  ret v4\n", IR_SDIV },
		{ "shl by the width",
		  "  v1 = const.i32 1\n  v2 = const.i32 32\n  v3 = shl.i32 v1, v2\n  ret v3\n", IR_SHL },
		{ "lshr by more than the width",
		  "  v1 = const.i64 1\n  v2 = const.i64 64\n  v3 = lshr.i64 v1, v2\n  v4 = trunc.i32.i64 v3\n  ret v4\n", IR_LSHR },
		{ "ashr by the width at 8 bits",
		  "  v1 = const.i8 1\n  v2 = const.i8 8\n  v3 = ashr.i8 v1, v2\n  v4 = zext.i32.i8 v3\n  ret v4\n", IR_ASHR },
		{ "float to int out of range",
		  "  v1 = const.f64 0x46293e5939a08cea\n  v2 = fptosi.i32.f64 v1\n  ret v2\n", IR_FPTOSI },
		{ "float to int of a NaN",
		  "  v1 = const.f64 0x7ff8000000000000\n  v2 = fptoui.i32.f64 v1\n  ret v2\n", IR_FPTOUI },
		{ "negative to unsigned",
		  "  v1 = const.f64 0xc014000000000000\n  v2 = fptoui.i32.f64 v1\n  ret v2\n", IR_FPTOUI }
	};
	struct fixture fixture;
	struct ir_func *func;
	char text[TEXT_SIZE];
	unsigned index;
	unsigned remaining;
	int opened;

	/* Each program must still trap after folding, with the same reason, and the operation must still be there. */
	for (index = 0;
	     index < sizeof(cases) / sizeof(cases[0]);
	     index++) {
		sprintf(text,
		    "func $main global () -> i32 {\n"
		    "b0:\n%s}\n", cases[index].body);
		expect_pass_keeps_meaning(cases[index].label, text, PASS_FOLD, -1);

		opened = fixture_open(&fixture, &zc_target_x86_64, text, 1);
		if (opened == 0) {
			run_pass(&fixture, PASS_FOLD);
			func = test_func(&fixture, "main");
			if (func != NULL) {
				remaining = count_op(func, cases[index].op);
				CHECK_U64(remaining, 1);
				if (remaining != 1)
					printf("  case: %s\n", cases[index].label);
			}
		}

		fixture_close(&fixture);

		/* The whole pipeline keeps the trap too. */
		expect_pass_keeps_meaning(cases[index].label, text, PASS_ALL, -1);
	}

	/* A division of two defined constants does fold, and the program gives the same exit code. */
	expect_pass_keeps_meaning("defined division",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 100\n"
	    "  v2 = const.i32 7\n"
	    "  v3 = sdiv.i32 v1, v2\n"
	    "  ret v3\n"
	    "}\n",
	    PASS_FOLD, 14);

	/* A division the dead-code pass may drop (constant divisor 3, 7, 5 and 0xffffffff unsigned) and one it may not (zero, -1, a register). */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global (i32 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = udiv.i32 v1, 3\n"
	    "  v4 = sdiv.i32 v1, 7\n"
	    "  v5 = srem.i32 v1, 5\n"
	    "  v6 = urem.i32 v1, 0\n"
	    "  v7 = sdiv.i32 v1, 0xffffffff\n"
	    "  v8 = udiv.i32 v1, v2\n"
	    "  v9 = udiv.i32 v1, 0xffffffff\n"
	    "  ret 0\n"
	    "}\n", 1);
	if (opened == 0) {
		run_pass(&fixture, PASS_DCE);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			CHECK_U64(count_op(func, IR_UREM), 1);
			CHECK_U64(count_op(func, IR_SDIV), 1);
			CHECK_U64(count_op(func, IR_UDIV), 1);
			CHECK_U64(count_op(func, IR_SREM), 0);
		}
	}

	fixture_close(&fixture);
}

/*
 * Builds the text of a floating program from row; binary is 1 for an operation of two operands.
 */
static void
format_float_text(
	char *text,
	const struct float_row *row,
	int binary)
{
	char left[64];
	char right[64];
	int wide;

	/* The wide formats (80 and 128 bits) write the constant as high:low, the others as one number. */
	wide = 0;
	if (strcmp(row->type, "f80") == 0 || strcmp(row->type, "f128") == 0)
		wide = 1;

	if (wide) {
		sprintf(left, "0x%lx:0x%lx", row->left_high, row->left_low);
		sprintf(right, "0x%lx:0x%lx", row->right_high, row->right_low);
	} else {
		sprintf(left, "0x%lx", row->left_low);
		sprintf(right, "0x%lx", row->right_low);
	}

	/* The operands are v1 and v2 and the result is v3. */
	if (binary) {
		sprintf(text,
		    "func $f global () -> i32 {\n"
		    "b0:\n"
		    "  v1 = const.%s %s\n"
		    "  v2 = const.%s %s\n"
		    "  v3 = %s.%s v1, v2\n"
		    "  ret 0\n"
		    "}\n",
		    row->type, left, row->type, right, row->op, row->type);
		return;
	}

	sprintf(text,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.%s %s\n"
	    "  v3 = %s.%s v1\n"
	    "  ret 0\n"
	    "}\n",
	    row->type, left, row->op, row->type);
}

/*
 * Folds the program of one row and checks that the operation became the expected floating constant.
 */
static void
check_float_row(
	const struct zc_target *target,
	const struct float_row *row,
	int binary)
{
	struct fixture fixture;
	struct ir_func *func;
	const struct ir_inst *inst;
	char text[TEXT_SIZE];
	int opened;

	format_float_text(text, row, binary);
	opened = fixture_open(&fixture, target, text, 1);
	if (opened == 0) {
		run_pass(&fixture, PASS_FOLD);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			inst = find_def(func, 3);
			CHECK(inst != NULL);
			if (inst != NULL) {
				CHECK_I64(inst->op, IR_CONST);
				CHECK_U64(inst->imm_low, row->expected_low);
				CHECK_U64(inst->imm_high, row->expected_high);
				if (inst->op != IR_CONST || inst->imm_low != (uint64_t)row->expected_low || inst->imm_high != (uint64_t)row->expected_high)
					printf("  row: %s.%s\n%s\n", row->op, row->type, text);
			}
		}
	}

	fixture_close(&fixture);
}

/*
 * Checks that the program of one row is not folded: the operation op is still there.
 */
static void
check_float_kept(
	const struct zc_target *target,
	const struct float_row *row,
	int binary,
	enum ir_op op)
{
	struct fixture fixture;
	struct ir_func *func;
	char text[TEXT_SIZE];
	unsigned remaining;
	int opened;

	format_float_text(text, row, binary);
	opened = fixture_open(&fixture, target, text, 1);
	if (opened == 0) {
		run_pass(&fixture, PASS_FOLD);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			remaining = count_op(func, op);
			CHECK_U64(remaining, 1);
			if (remaining != 1)
				printf("  kept row: %s.%s\n%s\n", row->op, row->type, text);
		}
	}

	fixture_close(&fixture);
}

/* Checks fold float. */
static void
test_fold_float(void)
{
	/* The bit patterns are IEEE 754 values written out by hand: 1.0 is 0x3ff0..., 2.0 is 0x4000..., 3.0 is 0x4008..., 0.5 is 0x3fe0.... */
	static const struct float_row folded_rows[] = {
		{ "fadd", "f64", 0, 0x3ff0000000000000ul, 0, 0x4000000000000000ul, 0, 0x4008000000000000ul },
		{ "fsub", "f64", 0, 0x3ff0000000000000ul, 0, 0x3ff0000000000000ul, 0, 0x0ul },
		{ "fmul", "f64", 0, 0x4000000000000000ul, 0, 0x3fe0000000000000ul, 0, 0x3ff0000000000000ul },
		{ "fdiv", "f64", 0, 0x3ff0000000000000ul, 0, 0x4008000000000000ul, 0, 0x3fd5555555555555ul },
		{ "fadd", "f64", 0, 0x3fb999999999999aul, 0, 0x3fc999999999999aul, 0, 0x3fd3333333333334ul },
		{ "fadd", "f64", 0, 0x7fefffffffffffffUL, 0, 0x7fefffffffffffffUL, 0, 0x7ff0000000000000ul },
		{ "fdiv", "f64", 0, 0x3ff0000000000000ul, 0, 0x0ul, 0, 0x7ff0000000000000ul },
		{ "fmul", "f64", 0, 0x8000000000000000ul, 0, 0x3ff0000000000000ul, 0, 0x8000000000000000ul },
		{ "fadd", "f32", 0, 0x3f800000ul, 0, 0x40000000ul, 0, 0x40400000ul },
		{ "fadd", "f32", 0, 0x3dcccccdul, 0, 0x3e4ccccdul, 0, 0x3e99999aul },
		{ "fdiv", "f32", 0, 0x3f800000ul, 0, 0x40400000ul, 0, 0x3eaaaaabul },
		{ "fadd", "f80", 0x3fff, 0x8000000000000000ul, 0x3fff, 0x8000000000000000ul, 0x4000, 0x8000000000000000ul }
	};
	static const struct float_row negate_rows[] = {
		{ "fneg", "f64", 0, 0x3ff0000000000000ul, 0, 0, 0, 0xbff0000000000000ul },
		{ "fneg", "f64", 0, 0x8000000000000000ul, 0, 0, 0, 0x0ul },
		{ "fneg", "f64", 0, 0x0ul, 0, 0, 0, 0x8000000000000000ul },
		{ "fneg", "f32", 0, 0x3f800000ul, 0, 0, 0, 0xbf800000ul }
	};
	/* binary128 on a target whose long double is binary128: 1.0 + 1.0 is 2.0. */
	static const struct float_row quad_row = {
		"fadd", "f128", 0x3fff000000000000ul, 0x0ul, 0x3fff000000000000ul, 0x0ul, 0x4000000000000000ul, 0x0ul
	};
	/* Operations that are invalid or read a NaN are not folded (a NaN's bits are not the same on every machine). */
	static const struct float_row kept_rows[] = {
		{ "fdiv", "f64", 0, 0x0ul, 0, 0x0ul, 0, 0 },
		{ "fsub", "f64", 0, 0x7ff0000000000000ul, 0, 0x7ff0000000000000ul, 0, 0 },
		{ "fadd", "f64", 0, 0x7ff8000000000000ul, 0, 0x3ff0000000000000ul, 0, 0 },
		{ "fmul", "f64", 0, 0x0ul, 0, 0x7ff0000000000000ul, 0, 0 }
	};
	static const struct float_row convert_rows[] = {
		{ "fpext.f64.f32", "f32", 0, 0x3fc00000ul, 0, 0, 0, 0x3ff8000000000000ul },
		{ "fptrunc.f32.f64", "f64", 0, 0x3fb999999999999aul, 0, 0, 0, 0x3dcccccdul }
	};
	struct fixture fixture;
	struct ir_func *func;
	const struct ir_inst *inst;
	char text[TEXT_SIZE];
	unsigned index;
	int opened;

	/* The four operations with exact and rounded results, on binary32, binary64 and the x87 format. */
	for (index = 0;
	     index < sizeof(folded_rows) / sizeof(folded_rows[0]);
	     index++)
		check_float_row(&zc_target_x86_64, &folded_rows[index], 1);

	for (index = 0;
	     index < sizeof(negate_rows) / sizeof(negate_rows[0]);
	     index++)
		check_float_row(&zc_target_x86_64, &negate_rows[index], 0);

	check_float_row(&zc_target_arm64, &quad_row, 1);

	/* NaNs and invalid operations stay for the run. */
	check_float_kept(&zc_target_x86_64, &kept_rows[0], 1, IR_FDIV);
	check_float_kept(&zc_target_x86_64, &kept_rows[1], 1, IR_FSUB);
	check_float_kept(&zc_target_x86_64, &kept_rows[2], 1, IR_FADD);
	check_float_kept(&zc_target_x86_64, &kept_rows[3], 1, IR_FMUL);

	/* The conversions between floating formats round once. */
	for (index = 0;
	     index < sizeof(convert_rows) / sizeof(convert_rows[0]);
	     index++) {
		sprintf(text,
		    "func $f global () -> i32 {\n"
		    "b0:\n"
		    "  v1 = const.%s 0x%lx\n"
		    "  v3 = %s v1\n"
		    "  ret 0\n"
		    "}\n",
		    convert_rows[index].type, convert_rows[index].left_low, convert_rows[index].op);
		opened = fixture_open(&fixture, &zc_target_x86_64, text, 1);
		if (opened == 0) {
			run_pass(&fixture, PASS_FOLD);
			verify_fixture(&fixture);
			func = test_func(&fixture, "f");
			if (func != NULL) {
				inst = find_def(func, 3);
				CHECK(inst != NULL);
				if (inst != NULL) {
					CHECK_I64(inst->op, IR_CONST);
					CHECK_U64(inst->imm_low, convert_rows[index].expected_low);
					CHECK_U64(inst->imm_high, 0);
				}
			}
		}

		fixture_close(&fixture);
	}

	/* Integer to float and back, and a widening to the x87 format: the program of constants folds down to constants. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 0xffffffff\n"
	    "  v2 = sitofp.f64.i32 v1\n"
	    "  v3 = uitofp.f64.i32 v1\n"
	    "  v4 = const.i32 0x1000001\n"
	    "  v5 = sitofp.f32.i32 v4\n"
	    "  v6 = const.f64 0xc004000000000000\n"
	    "  v7 = fptosi.i32.f64 v6\n"
	    "  v8 = const.f64 0x400c000000000000\n"
	    "  v9 = fptoui.i32.f64 v8\n"
	    "  v10 = const.f64 0x43d0000000000000\n"
	    "  v11 = fptosi.i64.f64 v10\n"
	    "  v12 = const.f64 0x3ff0000000000000\n"
	    "  v13 = fpext.f80.f64 v12\n"
	    "  ret 0\n"
	    "}\n", 1);
	if (opened == 0) {
		run_pass(&fixture, PASS_FOLD);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			inst = find_def(func, 2);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->imm_low, 0xbff0000000000000ul);
			inst = find_def(func, 3);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->imm_low, 0x41efffffffe00000ul);
			inst = find_def(func, 5);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->imm_low, 0x4b800000ul);
			inst = find_def(func, 7);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->imm_low, 0xfffffffeul);
			inst = find_def(func, 9);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->imm_low, 3);
			inst = find_def(func, 11);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->imm_low, 0x4000000000000000ul);
			inst = find_def(func, 13);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->imm_high, 0x3fff);
			CHECK_U64(inst->imm_low, 0x8000000000000000ul);
		}
	}

	fixture_close(&fixture);

	/* Comparisons of constants, including zeros of both signs and a NaN, fold to 0 or 1. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.f64 0x3ff0000000000000\n"
	    "  v2 = const.f64 0x4000000000000000\n"
	    "  v3 = fcmp.flt.f64 v1, v2\n"
	    "  v4 = fcmp.fge.f64 v1, v2\n"
	    "  v5 = const.f64 0x8000000000000000\n"
	    "  v6 = const.f64 0x0\n"
	    "  v7 = fcmp.feq.f64 v5, v6\n"
	    "  v8 = const.f64 0x7ff8000000000000\n"
	    "  v9 = fcmp.fne.f64 v8, v1\n"
	    "  v10 = fcmp.feq.f64 v8, v8\n"
	    "  v11 = fcmp.flt.f64 v8, v1\n"
	    "  ret 0\n"
	    "}\n", 1);
	if (opened == 0) {
		run_pass(&fixture, PASS_FOLD);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			inst = find_def(func, 3);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->imm_low, 1);
			inst = find_def(func, 4);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->imm_low, 0);
			inst = find_def(func, 7);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->imm_low, 1);
			inst = find_def(func, 9);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->imm_low, 1);
			inst = find_def(func, 10);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->imm_low, 0);
			inst = find_def(func, 11);
			CHECK_I64(inst->op, IR_CONST);
			CHECK_U64(inst->imm_low, 0);
		}
	}

	fixture_close(&fixture);

	/* A NaN is never copied, negated or converted at compile time: the operations stay. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.f64 0x7ff8000000000000\n"
	    "  v2 = fneg.f64 v1\n"
	    "  v3 = copy.f64 v1\n"
	    "  v4 = fptrunc.f32.f64 v1\n"
	    "  v5 = fadd.f64 v1, v1\n"
	    "  ret 0\n"
	    "}\n", 1);
	if (opened == 0) {
		run_pass(&fixture, PASS_FOLD);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			CHECK_U64(count_op(func, IR_FNEG), 1);
			CHECK_U64(count_op(func, IR_COPY), 1);
			CHECK_U64(count_op(func, IR_FPTRUNC), 1);
			CHECK_U64(count_op(func, IR_FADD), 1);
		}
	}

	fixture_close(&fixture);

	/* A program of floating constants gives the same exit code folded and unfolded: 1.0 / 3.0 * 3.0 truncated is 1. */
	expect_pass_keeps_meaning("float program",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.f64 0x3ff0000000000000\n"
	    "  v2 = const.f64 0x4008000000000000\n"
	    "  v3 = fdiv.f64 v1, v2\n"
	    "  v4 = fmul.f64 v3, v2\n"
	    "  v5 = fptosi.i32.f64 v4\n"
	    "  ret v5\n"
	    "}\n",
	    PASS_FOLD, 1);
}

/* Checks identities. */
static void
test_identities(void)
{
	static const struct identity_row rows[] = {
		{ "add", "v1", "0", COPY_OF_V1 },
		{ "add", "0", "v1", COPY_OF_V1 },
		{ "sub", "v1", "0", COPY_OF_V1 },
		{ "sub", "0", "v1", UNCHANGED },
		{ "mul", "v1", "1", COPY_OF_V1 },
		{ "mul", "1", "v1", COPY_OF_V1 },
		{ "mul", "v1", "0", ZERO },
		{ "mul", "0", "v1", ZERO },
		{ "and", "v1", "0", ZERO },
		{ "and", "0", "v1", ZERO },
		{ "and", "v1", "0xffffffff", UNCHANGED },
		{ "or", "v1", "0", COPY_OF_V1 },
		{ "or", "0", "v1", COPY_OF_V1 },
		{ "xor", "v1", "0", COPY_OF_V1 },
		{ "xor", "0", "v1", COPY_OF_V1 },
		{ "shl", "v1", "0", COPY_OF_V1 },
		{ "lshr", "v1", "0", COPY_OF_V1 },
		{ "ashr", "v1", "0", COPY_OF_V1 },
		{ "shl", "0", "v1", UNCHANGED },
		{ "udiv", "v1", "1", UNCHANGED },
		{ "sdiv", "v1", "1", UNCHANGED },
		{ "mul", "v1", "2", UNCHANGED },
		{ "add", "v1", "1", UNCHANGED }
	};
	struct fixture fixture;
	struct ir_func *func;
	const struct ir_inst *inst;
	char text[TEXT_SIZE];
	unsigned long failures;
	unsigned index;
	int opened;

	/* Each row applies one operation to the parameter and a constant, and folding must give the expected shape. */
	for (index = 0;
	     index < sizeof(rows) / sizeof(rows[0]);
	     index++) {
		failures = check_failures;
		sprintf(text,
		    "func $f global (i32 v1) -> i32 {\n"
		    "b0:\n"
		    "  v2 = %s.i32 %s, %s\n"
		    "  ret v2\n"
		    "}\n",
		    rows[index].op, rows[index].left, rows[index].right);
		opened = fixture_open(&fixture, &zc_target_x86_64, text, 1);
		if (opened == 0) {
			run_pass(&fixture, PASS_FOLD);
			verify_fixture(&fixture);
			func = test_func(&fixture, "f");
			if (func != NULL) {
				inst = find_def(func, 2);
				CHECK(inst != NULL);
				if (inst != NULL) {
					if (rows[index].expected == COPY_OF_V1) {
						CHECK_I64(inst->op, IR_COPY);
						CHECK_I64(inst->a[0].kind, IR_OPD_VREG);
						CHECK_U64(inst->a[0].u.vreg, 1);
						CHECK_I64(inst->type, IR_I32);
					} else if (rows[index].expected == ZERO) {
						CHECK_I64(inst->op, IR_CONST);
						CHECK_U64(inst->imm_low, 0);
					} else {
						CHECK(inst->op != IR_COPY);
						CHECK(inst->op != IR_CONST);
					}
				}
			}
		}

		fixture_close(&fixture);
		if (check_failures != failures)
			printf("  row: %s %s, %s\n", rows[index].op, rows[index].left, rows[index].right);
	}

	/* An immediate of a commutative operation is moved to the right, so a backend sees one shape. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 5, v1\n"
	    "  v3 = icmp.eq.i32 3, v1\n"
	    "  v4 = icmp.slt.i32 3, v1\n"
	    "  v5 = sub.i32 5, v1\n"
	    "  v6 = xor.i32 7, v1\n"
	    "  ret v2\n"
	    "}\n", 1);
	if (opened == 0) {
		run_pass(&fixture, PASS_FOLD);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			inst = find_def(func, 2);
			CHECK_I64(inst->op, IR_ADD);
			CHECK_I64(inst->a[0].kind, IR_OPD_VREG);
			CHECK_I64(inst->a[1].kind, IR_OPD_IMM);
			CHECK_U64(inst->a[1].u.imm, 5);
			inst = find_def(func, 3);
			CHECK_I64(inst->a[0].kind, IR_OPD_VREG);
			CHECK_I64(inst->a[1].kind, IR_OPD_IMM);
			CHECK_U64(inst->a[1].u.imm, 3);

			/* Less-than is not symmetric, so it is not swapped. */
			inst = find_def(func, 4);
			CHECK_I64(inst->a[0].kind, IR_OPD_IMM);
			CHECK_I64(inst->a[1].kind, IR_OPD_VREG);

			/* Subtraction is not commutative. */
			inst = find_def(func, 5);
			CHECK_I64(inst->a[0].kind, IR_OPD_IMM);
			CHECK_I64(inst->a[1].kind, IR_OPD_VREG);

			inst = find_def(func, 6);
			CHECK_I64(inst->a[0].kind, IR_OPD_VREG);
			CHECK_I64(inst->a[1].kind, IR_OPD_IMM);
		}
	}

	fixture_close(&fixture);

	/* Floating-point values have no identities (x + 0.0 changes -0.0, and a NaN has to stay a NaN), so these stay. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global (f64 v1) -> f64 {\n"
	    "b0:\n"
	    "  v2 = const.f64 0x0\n"
	    "  v3 = fadd.f64 v1, v2\n"
	    "  v4 = const.f64 0x3ff0000000000000\n"
	    "  v5 = fmul.f64 v3, v4\n"
	    "  ret v5\n"
	    "}\n", 1);
	if (opened == 0) {
		run_pass(&fixture, PASS_FOLD);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			CHECK_U64(count_op(func, IR_FADD), 1);
			CHECK_U64(count_op(func, IR_FMUL), 1);
		}
	}

	fixture_close(&fixture);

	/* A 64-bit product with 1 and a sum with 0 on the left, in a program that runs. */
	expect_pass_keeps_meaning("identities run",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i64 41\n"
	    "  v2 = call.i64 $id(i64 v1)\n"
	    "  v3 = mul.i64 v2, 1\n"
	    "  v4 = add.i64 0, v3\n"
	    "  v5 = trunc.i32.i64 v4\n"
	    "  v6 = add.i32 v5, 1\n"
	    "  ret v6\n"
	    "}\n"
	    "func $id local (i64 v1) -> i64 {\n"
	    "b0:\n"
	    "  ret v1\n"
	    "}\n",
	    PASS_FOLD, 42);
}

/* Checks copy propagate. */
static void
test_copy_propagate(void)
{
	struct fixture fixture;
	struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *inst;
	unsigned changes;
	int opened;

	/* A chain of copies is followed to its root, a reassignment of the root or of the copy stops the propagation for that copy, and nothing crosses a block. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global (i32 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = copy.i32 v1\n"
	    "  v4 = copy.i32 v3\n"
	    "  v5 = add.i32 v4, v3\n"
	    "  v3 = copy.i32 v2\n"
	    "  v6 = add.i32 v4, v3\n"
	    "  v1 = add.i32 v1, 1\n"
	    "  v7 = add.i32 v4, v3\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v8 = add.i32 v4, v3\n"
	    "  ret v8\n"
	    "}\n", 1);
	if (opened == 0) {
		changes = run_pass(&fixture, PASS_COPY);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			block = ir_block_at(func, 0);

			/* v4 is a copy of v3, which is a copy of v1: both operands of v5 become v1. */
			inst = ir_inst_at(block, 2);
			CHECK_I64(inst->op, IR_ADD);
			CHECK_U64(inst->a[0].u.vreg, 1);
			CHECK_U64(inst->a[1].u.vreg, 1);

			/* After v3 = copy v2 the old copy v4 of v1 still holds, and v3 is a copy of v2. */
			inst = ir_inst_at(block, 4);
			CHECK_U64(inst->a[0].u.vreg, 1);
			CHECK_U64(inst->a[1].u.vreg, 2);

			/* After v1 changes, v4 is no longer a copy of anything; v3 still is a copy of v2. */
			inst = ir_inst_at(block, 6);
			CHECK_U64(inst->a[0].u.vreg, 4);
			CHECK_U64(inst->a[1].u.vreg, 2);

			/* The next block starts with no known copies. */
			inst = ir_inst_at(ir_block_at(func, 1), 0);
			CHECK_U64(inst->a[0].u.vreg, 4);
			CHECK_U64(inst->a[1].u.vreg, 3);
			CHECK_U64(changes, 6);
		}
	}

	fixture_close(&fixture);

	/* An immediate goes into arithmetic, a store's value, a call's integer argument and a comparison, but not into an address, a return value, a size or a callee. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "declare func $g\n"
	    "func $f global (i64 v1, i32 v2, i64 v3) -> i32 {\n"
	    "b0:\n"
	    "  v4 = copy.i32 5\n"
	    "  v5 = add.i32 v4, v2\n"
	    "  store.i32 [v1+0], v4 align 4\n"
	    "  call.void $g(i32 v4, i64 v1)\n"
	    "  v6 = copy.i64 4096\n"
	    "  v7 = load.i32 [v6+0] align 4\n"
	    "  v8 = alloca v6 align 8\n"
	    "  v9 = call.i32 v6(i32 v4)\n"
	    "  v10 = icmp.slt.i32 v4, v7\n"
	    "  v11 = copy.i32 6\n"
	    "  ret v11\n"
	    "}\n", 1);
	if (opened == 0) {
		changes = run_pass(&fixture, PASS_COPY);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			block = ir_block_at(func, 0);

			/* v5 = add 5, v2. */
			inst = ir_inst_at(block, 1);
			CHECK_I64(inst->a[0].kind, IR_OPD_IMM);
			CHECK_U64(inst->a[0].u.imm, 5);

			/* The store's value is 5; its address stays a register. */
			inst = ir_inst_at(block, 2);
			CHECK_I64(inst->a[0].kind, IR_OPD_VREG);
			CHECK_I64(inst->a[1].kind, IR_OPD_IMM);

			/* The first argument of the call is 5, the second the register. */
			inst = ir_inst_at(block, 3);
			CHECK_I64(inst->call->args[0].value.kind, IR_OPD_IMM);
			CHECK_I64(inst->call->args[1].value.kind, IR_OPD_VREG);

			/* The load keeps its address register, and so do the size of the allocation and the callee of the call. */
			inst = ir_inst_at(block, 5);
			CHECK_I64(inst->op, IR_LOAD);
			CHECK_I64(inst->a[0].kind, IR_OPD_VREG);
			inst = ir_inst_at(block, 6);
			CHECK_I64(inst->op, IR_ALLOCA);
			CHECK_I64(inst->a[0].kind, IR_OPD_VREG);
			inst = ir_inst_at(block, 7);
			CHECK_I64(inst->call->callee.kind, IR_OPD_VREG);
			CHECK_I64(inst->call->args[0].value.kind, IR_OPD_IMM);

			/* The comparison takes the immediate on its left. */
			inst = ir_inst_at(block, 8);
			CHECK_I64(inst->a[0].kind, IR_OPD_IMM);

			/* A return takes a register. */
			inst = ir_inst_at(block, 10);
			CHECK_I64(inst->op, IR_RET);
			CHECK_I64(inst->a[0].kind, IR_OPD_VREG);
			CHECK_U64(changes, 5);
		}
	}

	fixture_close(&fixture);

	/* A copy of a symbol address goes into another copy only, so a call's argument and a load's address keep the register. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "declare func $g\n"
	    "object $obj size 16 align 8 local zero\n"
	    "func $f global () -> i64 {\n"
	    "b0:\n"
	    "  v1 = copy.i64 $obj+8\n"
	    "  v2 = copy.i64 v1\n"
	    "  call.void $g(i64 v1)\n"
	    "  v3 = load.i64 [v1+0] align 8\n"
	    "  ret v2\n"
	    "}\n", 1);
	if (opened == 0) {
		changes = run_pass(&fixture, PASS_COPY);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			block = ir_block_at(func, 0);
			inst = ir_inst_at(block, 1);
			CHECK_I64(inst->op, IR_COPY);
			CHECK_I64(inst->a[0].kind, IR_OPD_GLOBAL);
			inst = ir_inst_at(block, 2);
			CHECK_I64(inst->call->args[0].value.kind, IR_OPD_VREG);
			inst = ir_inst_at(block, 3);
			CHECK_I64(inst->a[0].kind, IR_OPD_VREG);
			CHECK_U64(changes, 1);
		}
	}

	fixture_close(&fixture);

	/* The same on a 32-bit target, where the address is an I32: the copy of the symbol address is followed, the call argument and load address keep the register. */
	opened = fixture_open(&fixture, &zc_target_i386,
	    "declare func $g\n"
	    "object $obj size 16 align 8 local zero\n"
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = copy.i32 $obj+8\n"
	    "  v2 = copy.i32 v1\n"
	    "  call.void $g(i32 v1)\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  ret v2\n"
	    "}\n", 1);
	if (opened == 0) {
		changes = run_pass(&fixture, PASS_COPY);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			block = ir_block_at(func, 0);
			inst = ir_inst_at(block, 1);
			CHECK_I64(inst->op, IR_COPY);
			CHECK_I64(inst->a[0].kind, IR_OPD_GLOBAL);
			inst = ir_inst_at(block, 2);
			CHECK_I64(inst->call->args[0].value.kind, IR_OPD_VREG);
			inst = ir_inst_at(block, 3);
			CHECK_I64(inst->a[0].kind, IR_OPD_VREG);
			CHECK_U64(changes, 1);
		}
	}

	fixture_close(&fixture);

	/* A floating copy is followed too, and a copy assigned again inside the block starts a new one. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global (f64 v1) -> f64 {\n"
	    "b0:\n"
	    "  v2 = copy.f64 v1\n"
	    "  v3 = fadd.f64 v2, v2\n"
	    "  v2 = copy.f64 v2\n"
	    "  v4 = fadd.f64 v2, v3\n"
	    "  ret v4\n"
	    "}\n", 1);
	if (opened == 0) {
		changes = run_pass(&fixture, PASS_COPY);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			block = ir_block_at(func, 0);
			inst = ir_inst_at(block, 1);
			CHECK_U64(inst->a[0].u.vreg, 1);
			CHECK_U64(inst->a[1].u.vreg, 1);
			inst = ir_inst_at(block, 3);
			CHECK_U64(inst->a[0].u.vreg, 1);
			CHECK_U64(inst->a[1].u.vreg, 3);
		}
	}

	fixture_close(&fixture);

	/* The propagation does not change what a program computes: a diamond with copies on both arms. */
	expect_pass_keeps_meaning("copies run",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 4\n"
	    "  v2 = copy.i32 v1\n"
	    "  v3 = icmp.eq.i32 v2, 4\n"
	    "  cbr v3, b1, b2\n"
	    "b1:\n"
	    "  v4 = copy.i32 v2\n"
	    "  v1 = add.i32 v4, 10\n"
	    "  br b3\n"
	    "b2:\n"
	    "  v1 = copy.i32 99\n"
	    "  br b3\n"
	    "b3:\n"
	    "  v5 = add.i32 v1, v2\n"
	    "  ret v5\n"
	    "}\n",
	    PASS_COPY, 18);
}

/* Checks the propagation of a copy across blocks. */
static void
test_single_copies(void)
{
	/* A copy of a parameter that nobody assigns is read through, in another block. */
	expect_pass_result("param copy across a branch",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = copy.i32 v1\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = add.i32 v2, 1\n"
	    "  ret v3\n"
	    "}\n",
	    PASS_SINGLE,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = copy.i32 v1\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = add.i32 v1, 1\n"
	    "  ret v3\n"
	    "}\n", 1);

	/* A parameter that is assigned again is two values, so the copy is kept. */
	expect_pass_result("param assigned again",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = copy.i32 v1\n"
	    "  v1 = add.i32 v1, 1\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = add.i32 v2, 1\n"
	    "  ret v3\n"
	    "}\n",
	    PASS_SINGLE,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = copy.i32 v1\n"
	    "  v1 = add.i32 v1, 1\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = add.i32 v2, 1\n"
	    "  ret v3\n"
	    "}\n", 0);

	/* A parameter that is assigned once, to a constant, on one path still has the value it was called with on the other: the copy is not the constant. */
	expect_pass_result("param assigned once to a constant",
	    "func $f global (i32 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = copy.i32 v1\n"
	    "  cbr v2, b1, b2\n"
	    "b1:\n"
	    "  v1 = const.i32 5\n"
	    "  br b2\n"
	    "b2:\n"
	    "  v4 = add.i32 v3, 1\n"
	    "  ret v4\n"
	    "}\n",
	    PASS_SINGLE,
	    "func $f global (i32 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = copy.i32 v1\n"
	    "  cbr v2, b1, b2\n"
	    "b1:\n"
	    "  v1 = const.i32 5\n"
	    "  br b2\n"
	    "b2:\n"
	    "  v4 = add.i32 v3, 1\n"
	    "  ret v4\n"
	    "}\n", 0);

	/* A register assigned twice is not a single copy. */
	expect_pass_result("two assignments",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v2 = copy.i32 v1\n"
	    "  br b3\n"
	    "b2:\n"
	    "  v2 = copy.i32 5\n"
	    "  br b3\n"
	    "b3:\n"
	    "  ret v2\n"
	    "}\n",
	    PASS_SINGLE,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v2 = copy.i32 v1\n"
	    "  br b3\n"
	    "b2:\n"
	    "  v2 = copy.i32 5\n"
	    "  br b3\n"
	    "b3:\n"
	    "  ret v2\n"
	    "}\n", 0);

	/* A source set once, before the copy in the same block, is read through. */
	expect_pass_result("source set earlier in the block",
	    "func $f global (i64 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  v3 = copy.i32 v2\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v4 = add.i32 v3, 1\n"
	    "  ret v4\n"
	    "}\n",
	    PASS_SINGLE,
	    "func $f global (i64 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  v3 = copy.i32 v2\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v4 = add.i32 v2, 1\n"
	    "  ret v4\n"
	    "}\n", 1);

	/* In a loop, a use between the source's assignment and the copy sees the previous iteration's copy: it stays, the use after the loop changes. */
	expect_pass_result("loop carried copy",
	    "func $f global (i64 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v4 = load.i32 [v1+0] align 4\n"
	    "  v6 = add.i32 v3, 1\n"
	    "  v3 = copy.i32 v4\n"
	    "  cbr v2, b1, b2\n"
	    "b2:\n"
	    "  v7 = add.i32 v3, v6\n"
	    "  ret v7\n"
	    "}\n",
	    PASS_SINGLE,
	    "func $f global (i64 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v4 = load.i32 [v1+0] align 4\n"
	    "  v6 = add.i32 v3, 1\n"
	    "  v3 = copy.i32 v4\n"
	    "  cbr v2, b1, b2\n"
	    "b2:\n"
	    "  v7 = add.i32 v4, v6\n"
	    "  ret v7\n"
	    "}\n", 1);

	/* A register set once to an integer constant becomes the constant where the position takes one; a return value does not. */
	expect_pass_result("integer constant",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = copy.i32 5\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = add.i32 v1, v2\n"
	    "  ret v2\n"
	    "}\n",
	    PASS_SINGLE,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = copy.i32 5\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = add.i32 v1, 5\n"
	    "  ret v2\n"
	    "}\n", 1);

	/* A function that calls setjmp keeps every value as it is. */
	expect_pass_result("returns twice",
	    "func $f global returnstwice (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = copy.i32 v1\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = add.i32 v2, 1\n"
	    "  ret v3\n"
	    "}\n",
	    PASS_SINGLE,
	    "func $f global returnstwice (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = copy.i32 v1\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = add.i32 v2, 1\n"
	    "  ret v3\n"
	    "}\n", 0);
}

/* Checks the redirection of a branch whose target tests a constant. */
static void
test_thread_constant(void)
{
	static const char *const unchanged[] = {
		/* The register is last set by arithmetic. */
		"func $f global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = const.i32 1\n"
		"  v2 = add.i32 v2, v1\n"
		"  br b1\n"
		"b1:\n"
		"  v3 = icmp.ne.i32 v2, 0\n"
		"  cbr v3, b2, b3\n"
		"b2:\n"
		"  ret 10\n"
		"b3:\n"
		"  ret 20\n"
		"}\n",
		/* The target has three instructions. */
		"func $f global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = const.i32 1\n"
		"  br b1\n"
		"b1:\n"
		"  v3 = icmp.ne.i32 v2, 0\n"
		"  v4 = add.i32 v3, v1\n"
		"  cbr v3, b2, b3\n"
		"b2:\n"
		"  ret v4\n"
		"b3:\n"
		"  ret 20\n"
		"}\n",
		/* The comparison is against a register. */
		"func $f global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = const.i32 1\n"
		"  br b1\n"
		"b1:\n"
		"  v3 = icmp.ne.i32 v2, v1\n"
		"  cbr v3, b2, b3\n"
		"b2:\n"
		"  ret 10\n"
		"b3:\n"
		"  ret 20\n"
		"}\n",
		/* The register is not set in the branching block. */
		"func $f global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  br b1\n"
		"b1:\n"
		"  v3 = icmp.ne.i32 v1, 0\n"
		"  cbr v3, b2, b3\n"
		"b2:\n"
		"  ret 10\n"
		"b3:\n"
		"  ret 20\n"
		"}\n"
	};
	unsigned index;

	/* The comparison and the branch: each side gets the constant the comparison would have set and goes straight to its destination. */
	expect_pass_result("compare and branch",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v2 = const.i32 1\n"
	    "  br b3\n"
	    "b2:\n"
	    "  v2 = const.i32 0\n"
	    "  br b3\n"
	    "b3:\n"
	    "  v3 = icmp.ne.i32 v2, 0\n"
	    "  cbr v3, b4, b5\n"
	    "b4:\n"
	    "  ret 10\n"
	    "b5:\n"
	    "  ret 20\n"
	    "}\n",
	    PASS_THREAD,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v2 = const.i32 1\n"
	    "  v3 = const.i32 1\n"
	    "  br b4\n"
	    "b2:\n"
	    "  v2 = const.i32 0\n"
	    "  v3 = const.i32 0\n"
	    "  br b5\n"
	    "b3:\n"
	    "  v3 = icmp.ne.i32 v2, 0\n"
	    "  cbr v3, b4, b5\n"
	    "b4:\n"
	    "  ret 10\n"
	    "b5:\n"
	    "  ret 20\n"
	    "}\n", 2);

	/* The branch on the register itself needs no new instruction; a copy of an immediate counts as a constant. */
	expect_pass_result("branch only",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v2 = copy.i32 0\n"
	    "  br b3\n"
	    "b2:\n"
	    "  v2 = const.i32 0\n"
	    "  br b3\n"
	    "b3:\n"
	    "  cbr v2, b4, b5\n"
	    "b4:\n"
	    "  ret 10\n"
	    "b5:\n"
	    "  ret 20\n"
	    "}\n",
	    PASS_THREAD,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v2 = copy.i32 0\n"
	    "  br b5\n"
	    "b2:\n"
	    "  v2 = const.i32 0\n"
	    "  br b5\n"
	    "b3:\n"
	    "  cbr v2, b4, b5\n"
	    "b4:\n"
	    "  ret 10\n"
	    "b5:\n"
	    "  ret 20\n"
	    "}\n", 2);

	/* The comparison reads the register at its width: 2^32 is nonzero as a 64-bit value. */
	expect_pass_result("wide register",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v2 = const.i64 4294967296\n"
	    "  br b3\n"
	    "b2:\n"
	    "  v2 = const.i64 0\n"
	    "  br b3\n"
	    "b3:\n"
	    "  v3 = icmp.ne.i64 v2, 0\n"
	    "  cbr v3, b4, b5\n"
	    "b4:\n"
	    "  ret 10\n"
	    "b5:\n"
	    "  ret 20\n"
	    "}\n",
	    PASS_THREAD,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v2 = const.i64 0x100000000\n"
	    "  v3 = const.i32 1\n"
	    "  br b4\n"
	    "b2:\n"
	    "  v2 = const.i64 0\n"
	    "  v3 = const.i32 0\n"
	    "  br b5\n"
	    "b3:\n"
	    "  v3 = icmp.ne.i64 v2, 0\n"
	    "  cbr v3, b4, b5\n"
	    "b4:\n"
	    "  ret 10\n"
	    "b5:\n"
	    "  ret 20\n"
	    "}\n", 2);

	/* Shapes the pass must not touch. */
	for (index = 0;
	     index < sizeof(unchanged) / sizeof(unchanged[0]);
	     index++)
		expect_pass_result("not redirected", unchanged[index], PASS_THREAD, unchanged[index], 0);

	/* The redirected program computes the same value on both sides. */
	expect_pass_keeps_meaning("redirected true side",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 1\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v2 = const.i32 1\n"
	    "  br b3\n"
	    "b2:\n"
	    "  v2 = const.i32 0\n"
	    "  br b3\n"
	    "b3:\n"
	    "  v3 = icmp.ne.i32 v2, 0\n"
	    "  cbr v3, b4, b5\n"
	    "b4:\n"
	    "  ret 10\n"
	    "b5:\n"
	    "  ret 20\n"
	    "}\n",
	    PASS_THREAD, 10);
	expect_pass_keeps_meaning("redirected false side",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 0\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v2 = const.i32 1\n"
	    "  br b3\n"
	    "b2:\n"
	    "  v2 = const.i32 0\n"
	    "  br b3\n"
	    "b3:\n"
	    "  v3 = icmp.ne.i32 v2, 0\n"
	    "  cbr v3, b4, b5\n"
	    "b4:\n"
	    "  ret 10\n"
	    "b5:\n"
	    "  ret 20\n"
	    "}\n",
	    PASS_THREAD, 20);
}

/* Checks the release of slots whose address does not escape. */
static void
test_release_slots(void)
{
	static const char *const kept[] = {
		/* The address is passed to a call. */
		"declare func $g\n"
		"func $f global () -> i32 {\n"
		"  slot s0 size 4 align 4 taken \"x\"\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  store.i32 [v1+0], 5 align 4\n"
		"  call.void $g(i64 v1)\n"
		"  v2 = load.i32 [v1+0] align 4\n"
		"  ret v2\n"
		"}\n",
		/* A volatile access. */
		"func $f global () -> i32 {\n"
		"  slot s0 size 4 align 4 taken \"x\"\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  store.i32 [v1+0], 5 align 4 !volatile\n"
		"  v2 = load.i32 [v1+0] align 4\n"
		"  ret v2\n"
		"}\n",
		/* A partial access. */
		"func $f global () -> i32 {\n"
		"  slot s0 size 4 align 4 taken \"x\"\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  store.i32 [v1+0], 5 align 4\n"
		"  v2 = load.i8 [v1+0] align 1\n"
		"  v3 = zext.i32.i8 v2\n"
		"  ret v3\n"
		"}\n"
	};
	struct fixture fixture;
	struct ir_func *func;
	unsigned changes;
	unsigned index;
	int opened;

	/* A slot whose address is only loaded from and stored to loses its mark, and the next promotion removes the load. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global () -> i32 {\n"
	    "  slot s0 size 4 align 4 taken \"x\"\n"
	    "b0:\n"
	    "  v1 = slotaddr s0\n"
	    "  store.i32 [v1+0], 5 align 4\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  ret v2\n"
	    "}\n", 1);
	if (opened == 0) {
		changes = run_pass(&fixture, PASS_RELEASE);
		verify_fixture(&fixture);
		CHECK_U64(changes, 1);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			CHECK_I64(ir_slot_at(func, 0)->address_taken, 0);
			CHECK_U64(count_op(func, IR_LOAD), 1);
		}

		changes = run_pass(&fixture, PASS_PROMOTE);
		verify_fixture(&fixture);
		CHECK_U64(changes, 1);
		func = test_func(&fixture, "f");
		if (func != NULL)
			CHECK_U64(count_op(func, IR_LOAD), 0);
	}

	fixture_close(&fixture);

	/* A slot whose address escapes, is accessed in part, or is accessed volatile keeps its mark. */
	for (index = 0;
	     index < sizeof(kept) / sizeof(kept[0]);
	     index++) {
		opened = fixture_open(&fixture, &zc_target_x86_64, kept[index], 1);
		if (opened == 0) {
			changes = run_pass(&fixture, PASS_RELEASE);
			CHECK_U64(changes, 0);
			func = test_func(&fixture, "f");
			if (func != NULL)
				CHECK_I64(ir_slot_at(func, 0)->address_taken, 1);
		}

		fixture_close(&fixture);
	}
}

/* Checks dead code. */
static void
test_dead_code(void)
{
	struct fixture fixture;
	struct ir_func *func;
	const struct ir_inst *inst;
	struct zc_buf printed;
	unsigned changes;
	int opened;

	/* A chain whose end is never read goes away completely: the middle only dies once the end is gone. */
	expect_function_text("unused chain",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  v3 = mul.i32 v2, 2\n"
	    "  v4 = neg.i32 v3\n"
	    "  ret v1\n"
	    "}\n",
	    PASS_DCE,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  ret v1\n"
	    "}\n");

	/* A value that is read, directly or in another block, stays. */
	expect_function_text("used values",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  v3 = mul.i32 v1, 3\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  ret v2\n"
	    "b2:\n"
	    "  ret v1\n"
	    "}\n",
	    PASS_DCE,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  ret v2\n"
	    "b2:\n"
	    "  ret v1\n"
	    "}\n");

	/* A register assigned twice: the first assignment is overwritten before any read and dies, the second is read. */
	expect_function_text("overwritten",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  v2 = add.i32 v1, 2\n"
	    "  ret v2\n"
	    "}\n",
	    PASS_DCE,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 2\n"
	    "  ret v2\n"
	    "}\n");

	/* A register overwritten in the next block before any read: the first assignment is dead, the second is read. */
	expect_function_text("overwritten across blocks",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v2 = add.i32 v1, 2\n"
	    "  br b2\n"
	    "b2:\n"
	    "  ret v2\n"
	    "}\n",
	    PASS_DCE,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v2 = add.i32 v1, 2\n"
	    "  br b2\n"
	    "b2:\n"
	    "  ret v2\n"
	    "}\n");

	/* A loop-carried register is live around the loop and stays. */
	expect_function_text("loop carried",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = const.i32 0\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v2 = add.i32 v2, 1\n"
	    "  v3 = icmp.slt.i32 v2, 10\n"
	    "  cbr v3, b1, b2\n"
	    "b2:\n"
	    "  ret v1\n"
	    "}\n",
	    PASS_DCE,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = const.i32 0\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v2 = add.i32 v2, 1\n"
	    "  v3 = icmp.slt.i32 v2, 10\n"
	    "  cbr v3, b1, b2\n"
	    "b2:\n"
	    "  ret v1\n"
	    "}\n");

	/* Instructions with an effect stay: a store, a call whose result is unused, a volatile load, an allocation; an ordinary unused load and the unused arithmetic go. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "declare func $g\n"
	    "func $f global (i64 v1) -> i32 {\n"
	    "b0:\n"
	    "  store.i32 [v1+0], 1 align 4\n"
	    "  v2 = call.i32 $g()\n"
	    "  v3 = load.i32 [v1+0] align 4 !volatile\n"
	    "  v4 = load.i32 [v1+4] align 4\n"
	    "  v5 = alloca 16 align 8\n"
	    "  v6 = globaladdr $g\n"
	    "  v8 = const.f64 0x0\n"
	    "  v7 = fadd.f64 v8, v8\n"
	    "  ret 0\n"
	    "}\n", 1);
	if (opened == 0) {
		changes = run_pass(&fixture, PASS_DCE);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			CHECK_U64(count_op(func, IR_STORE), 1);
			CHECK_U64(count_op(func, IR_CALL), 1);
			CHECK_U64(count_op(func, IR_LOAD), 1);
			CHECK_U64(count_op(func, IR_ALLOCA), 1);
			CHECK_U64(count_op(func, IR_GLOBALADDR), 0);
			CHECK_U64(count_op(func, IR_FADD), 0);
			CHECK_U64(count_op(func, IR_CONST), 0);
			CHECK_U64(changes, 4);
		}
	}

	fixture_close(&fixture);

	/* A copy of a register to itself changes nothing and goes. */
	expect_function_text("self copy",
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v1 = copy.i32 v1\n"
	    "  ret v1\n"
	    "}\n",
	    PASS_DCE,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  ret v1\n"
	    "}\n");

	/* The only instruction that assigns a register stays while the register is read anywhere, so the function still verifies: here the read is in a block no path reaches. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 5\n"
	    "  ret 0\n"
	    "b1:\n"
	    "  ret v1\n"
	    "}\n", 1);
	if (opened == 0) {
		run_pass(&fixture, PASS_DCE);
		verify_fixture(&fixture);
		func = test_func(&fixture, "f");
		if (func != NULL)
			CHECK_U64(count_op(func, IR_CONST), 1);
	}

	fixture_close(&fixture);

	/* Slots nothing refers to are dropped and the numbers of the rest follow: s1 goes, s2 becomes s1, and the aggregate parameter's slot (s0, which the back end fills) stays. */
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "agg A0 size 16 align 8 leaves 0:i64 8:i64\n"
	    "func $f global (blk A0 s0, i32 v1) -> i32 {\n"
	    "  slot s0 size 16 align 8 taken\n"
	    "  slot s1 size 4 align 4 local \"dead\"\n"
	    "  slot s2 size 8 align 8 taken \"live\"\n"
	    "b0:\n"
	    "  v2 = slotaddr s1\n"
	    "  v3 = slotaddr s2\n"
	    "  store.i32 [v3+0], v1 align 4\n"
	    "  v4 = load.i32 [v3+0] align 4\n"
	    "  ret v4\n"
	    "}\n", 1);
	if (opened == 0) {
		changes = run_pass(&fixture, PASS_DCE);
		verify_fixture(&fixture);
		print_function(&fixture, "f", &printed);
		CHECK_STR(text_of(&printed),
		    "agg A0 size 16 align 8 leaves 0:i64 8:i64\n"
		    "func $f global (blk A0 s0, i32 v1) -> i32 {\n"
		    "  slot s0 size 16 align 8 taken\n"
		    "  slot s1 size 8 align 8 taken \"live\"\n"
		    "b0:\n"
		    "  v3 = slotaddr s1\n"
		    "  store.i32 [v3+0], v1 align 4\n"
		    "  v4 = load.i32 [v3+0] align 4\n"
		    "  ret v4\n"
		    "}\n");
		CHECK_U64(changes, 2);
		zc_buf_free(&printed);
	}

	fixture_close(&fixture);

	/* Nothing to remove reports nothing and leaves the function as it was. */
	changes = 1;
	opened = fixture_open(&fixture, &zc_target_x86_64,
	    "func $f global (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  ret v2\n"
	    "}\n", 1);
	if (opened == 0) {
		changes = run_pass(&fixture, PASS_DCE);
		func = test_func(&fixture, "f");
		if (func != NULL) {
			inst = ir_inst_at(ir_block_at(func, 0), 0);
			CHECK_I64(inst->op, IR_ADD);
		}
	}

	CHECK_U64(changes, 0);
	fixture_close(&fixture);
}

/*
 * Runs the passes one after the other over the text, checking that every function still verifies after each of them.
 */
static void
verify_all_passes(
	const char *label,
	const char *text,
	const struct zc_target *target)
{
	static const int passes[] = { PASS_CFG, PASS_PROMOTE, PASS_FOLD, PASS_CSE, PASS_COPY, PASS_DCE, PASS_CFG, PASS_FOLD, PASS_CSE, PASS_COPY, PASS_DCE };
	struct fixture fixture;
	struct ir_symbol *symbol;
	unsigned long failures;
	uint32_t count;
	uint32_t index;
	unsigned pass_number;
	int opened;
	int verified;

	failures = check_failures;
	opened = fixture_open(&fixture, target, text, 1);
	if (opened != 0) {
		fixture_close(&fixture);
		return;
	}

	/* After each pass, every defined function must satisfy the rules of the IR. */
	for (pass_number = 0;
	     pass_number < sizeof(passes) / sizeof(passes[0]);
	     pass_number++) {
		run_pass(&fixture, passes[pass_number]);
		count = ir_symbol_count(&fixture.module);
		for (index = 0;
		     index < count;
		     index++) {
			symbol = ir_symbol_at(&fixture.module, index);
			if (symbol->func == NULL)
				continue;

			verified = ir_verify_func(&fixture.module, symbol->func, &fixture.diag);
			CHECK_I64(verified, 0);
			if (verified != 0) {
				show_log(fixture.log);
				printf("  case: %s, pass %d (step %u), function %s\n", label, passes[pass_number], pass_number, symbol->name);
			}
		}
	}

	if (check_failures != failures)
		printf("  program: %s\n", label);

	fixture_close(&fixture);
}

/* Checks the sharing of repeated computations and loads along chains of blocks. */
static void
test_cse(void)
{
	struct fixture fixture;
	struct ir_func *func;
	const struct ir_inst *inst;
	char *text;
	size_t length;
	unsigned changes;
	unsigned block_number;
	int opened;

	/* A computation repeated in a block with one predecessor, and below it, becomes a copy; a comparison's copy has the type of its result, not of its operands. */
	expect_function_text("repeated computation along a chain",
	    "func $f global (i64 v1, i64 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = add.i64 v1, v2\n"
	    "  v5 = icmp.slt.i64 v1, v2\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v4 = add.i64 v1, v2\n"
	    "  v6 = icmp.slt.i64 v1, v2\n"
	    "  cbr v5, b2, b3\n"
	    "b2:\n"
	    "  v7 = add.i64 v1, v2\n"
	    "  v8 = sub.i64 v1, v2\n"
	    "  ret v6\n"
	    "b3:\n"
	    "  v9 = mul.i64 v3, v4\n"
	    "  ret v5\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i64 v1, i64 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = add.i64 v1, v2\n"
	    "  v5 = icmp.slt.i64 v1, v2\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v4 = copy.i64 v3\n"
	    "  v6 = copy.i32 v5\n"
	    "  cbr v5, b2, b3\n"
	    "b2:\n"
	    "  v7 = copy.i64 v3\n"
	    "  v8 = sub.i64 v1, v2\n"
	    "  ret v6\n"
	    "b3:\n"
	    "  v9 = mul.i64 v3, v4\n"
	    "  ret v5\n"
	    "}\n");

	/* A reassigned operand ends the sharing; what one branch learns is not known to its sibling; a join point knows nothing of its predecessors. */
	expect_function_text("siblings and joins",
	    "func $f global (i32 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = add.i32 v1, v2\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v1 = add.i32 v1, 1\n"
	    "  v4 = add.i32 v1, v2\n"
	    "  br b3\n"
	    "b2:\n"
	    "  v5 = add.i32 v1, v2\n"
	    "  br b3\n"
	    "b3:\n"
	    "  v6 = add.i32 v1, v2\n"
	    "  ret v6\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i32 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = add.i32 v1, v2\n"
	    "  cbr v1, b1, b2\n"
	    "b1:\n"
	    "  v1 = add.i32 v1, 1\n"
	    "  v4 = add.i32 v1, v2\n"
	    "  br b3\n"
	    "b2:\n"
	    "  v5 = copy.i32 v3\n"
	    "  br b3\n"
	    "b3:\n"
	    "  v6 = add.i32 v1, v2\n"
	    "  ret v6\n"
	    "}\n");

	/* The register that holds the value being assigned again ends the sharing. */
	expect_function_text("result reassigned",
	    "func $f global (i32 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = add.i32 v1, v2\n"
	    "  v3 = copy.i32 5\n"
	    "  v4 = add.i32 v1, v2\n"
	    "  ret v4\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i32 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = add.i32 v1, v2\n"
	    "  v3 = copy.i32 5\n"
	    "  v4 = add.i32 v1, v2\n"
	    "  ret v4\n"
	    "}\n");

	/* A load of an address already loaded from or stored to is a copy of that value, while a store to the same base at another range, and nothing else, leaves the known values alone. */
	expect_function_text("loads and stores",
	    "func $f global (i64 v1, i64 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  v4 = load.i32 [v1+0] align 4\n"
	    "  v5 = load.i32 [v1+4] align 4\n"
	    "  store.i32 [v1+8], v5 align 4\n"
	    "  v6 = load.i32 [v1+0] align 4\n"
	    "  v7 = load.i32 [v1+8] align 4\n"
	    "  v8 = load.i64 [v1+0] align 8\n"
	    "  store.i32 [v2+0], v5 align 4\n"
	    "  v9 = load.i32 [v1+0] align 4\n"
	    "  v10 = load.i32 [v2+0] align 4\n"
	    "  ret v9\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i64 v1, i64 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  v4 = copy.i32 v3\n"
	    "  v5 = load.i32 [v1+4] align 4\n"
	    "  store.i32 [v1+8], v5 align 4\n"
	    "  v6 = copy.i32 v3\n"
	    "  v7 = copy.i32 v5\n"
	    "  v8 = load.i64 [v1+0] align 8\n"
	    "  store.i32 [v2+0], v5 align 4\n"
	    "  v9 = load.i32 [v1+0] align 4\n"
	    "  v10 = copy.i32 v5\n"
	    "  ret v9\n"
	    "}\n");

	/* A store that overlaps a known value gives it up, even a narrower one inside it; a store of another type at the same address is not a value to forward; a value whose register was assigned again is not forwarded. */
	expect_function_text("overlap and types",
	    "func $f global (i64 v1, i32 v2, i8 v3, i64 v4) -> i32 {\n"
	    "b0:\n"
	    "  v5 = load.i32 [v1+0] align 4\n"
	    "  store.i8 [v1+2], v3 align 1\n"
	    "  v6 = load.i32 [v1+0] align 4\n"
	    "  store.i64 [v1+16], v4 align 8\n"
	    "  v7 = load.i32 [v1+16] align 4\n"
	    "  store.i32 [v1+32], v2 align 4\n"
	    "  v2 = add.i32 v2, 1\n"
	    "  v8 = load.i32 [v1+32] align 4\n"
	    "  ret v8\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i64 v1, i32 v2, i8 v3, i64 v4) -> i32 {\n"
	    "b0:\n"
	    "  v5 = load.i32 [v1+0] align 4\n"
	    "  store.i8 [v1+2], v3 align 1\n"
	    "  v6 = load.i32 [v1+0] align 4\n"
	    "  store.i64 [v1+16], v4 align 8\n"
	    "  v7 = load.i32 [v1+16] align 4\n"
	    "  store.i32 [v1+32], v2 align 4\n"
	    "  v2 = add.i32 v2, 1\n"
	    "  v8 = load.i32 [v1+32] align 4\n"
	    "  ret v8\n"
	    "}\n");

	/* A base register that is assigned again no longer names the address a known value was at; a slot's address held by two registers names one base. */
	expect_function_text("base reassigned and slots",
	    "func $f global (i64 v1) -> i32 {\n"
	    "  slot s0 size 8 align 8 taken\n"
	    "  slot s1 size 8 align 8 taken\n"
	    "b0:\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  v1 = add.i64 v1, 8\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  v4 = slotaddr s0\n"
	    "  v5 = slotaddr s1\n"
	    "  store.i32 [v4+0], v2 align 4\n"
	    "  store.i32 [v5+0], v3 align 4\n"
	    "  v6 = slotaddr s0\n"
	    "  v7 = load.i32 [v6+0] align 4\n"
	    "  ret v7\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i64 v1) -> i32 {\n"
	    "  slot s0 size 8 align 8 taken\n"
	    "  slot s1 size 8 align 8 taken\n"
	    "b0:\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  v1 = add.i64 v1, 8\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  v4 = slotaddr s0\n"
	    "  v5 = slotaddr s1\n"
	    "  store.i32 [v4+0], v2 align 4\n"
	    "  store.i32 [v5+0], v3 align 4\n"
	    "  v6 = slotaddr s0\n"
	    "  v7 = copy.i32 v2\n"
	    "  ret v7\n"
	    "}\n");

	/* A call, and a volatile access, give up every known value; a volatile load is never a copy. */
	expect_function_text("calls and volatile",
	    "declare func $g\n"
	    "func $f global (i64 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  call.void $g(i64 v1)\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  v4 = load.i32 [v1+0] align 4\n"
	    "  v5 = load.i32 [v1+0] align 4 !volatile\n"
	    "  v6 = load.i32 [v1+0] align 4\n"
	    "  v7 = load.i32 [v1+0] align 4 !volatile\n"
	    "  ret v6\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i64 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  call.void $g(i64 v1)\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  v4 = copy.i32 v3\n"
	    "  v5 = load.i32 [v1+0] align 4 !volatile\n"
	    "  v6 = load.i32 [v1+0] align 4\n"
	    "  v7 = load.i32 [v1+0] align 4 !volatile\n"
	    "  ret v6\n"
	    "}\n");

	/* A store through a register gives up a value known in a frame slot, and a store to a slot gives up a value known through a register: the register may hold the slot's address. */
	expect_function_text("slots and registers",
	    "func $f global (i64 v1, i32 v2, i32 v3) -> i32 {\n"
	    "  slot s0 size 8 align 8 taken\n"
	    "b0:\n"
	    "  v4 = slotaddr s0\n"
	    "  store.i32 [v4+0], v2 align 4\n"
	    "  store.i32 [v1+0], v3 align 4\n"
	    "  v5 = load.i32 [v4+0] align 4\n"
	    "  v6 = load.i32 [v1+0] align 4\n"
	    "  store.i32 [v4+0], v2 align 4\n"
	    "  v7 = load.i32 [v1+0] align 4\n"
	    "  v8 = load.i32 [v4+0] align 4\n"
	    "  ret v7\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i64 v1, i32 v2, i32 v3) -> i32 {\n"
	    "  slot s0 size 8 align 8 taken\n"
	    "b0:\n"
	    "  v4 = slotaddr s0\n"
	    "  store.i32 [v4+0], v2 align 4\n"
	    "  store.i32 [v1+0], v3 align 4\n"
	    "  v5 = load.i32 [v4+0] align 4\n"
	    "  v6 = copy.i32 v3\n"
	    "  store.i32 [v4+0], v2 align 4\n"
	    "  v7 = load.i32 [v1+0] align 4\n"
	    "  v8 = copy.i32 v2\n"
	    "  ret v7\n"
	    "}\n");

	/* A store to one symbol leaves the values at other ranges of that symbol, and gives up those of another symbol; a store through a register and a store to a symbol give up each other's values. */
	expect_function_text("symbols",
	    "object $a size 16 align 8 global zero\n"
	    "object $b size 16 align 8 global zero\n"
	    "func $f global (i64 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = load.i32 [$a+0] align 4\n"
	    "  store.i32 [$a+4], v2 align 4\n"
	    "  v4 = load.i32 [$a+0] align 4\n"
	    "  v5 = load.i32 [$a+4] align 4\n"
	    "  store.i32 [$b+0], v2 align 4\n"
	    "  v6 = load.i32 [$a+0] align 4\n"
	    "  store.i32 [v1+0], v2 align 4\n"
	    "  v7 = load.i32 [$a+0] align 4\n"
	    "  v8 = load.i32 [$b+0] align 4\n"
	    "  store.i32 [$a+8], v2 align 4\n"
	    "  v9 = load.i32 [v1+0] align 4\n"
	    "  v10 = load.i32 [$a+0] align 4\n"
	    "  ret v9\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i64 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = load.i32 [$a+0] align 4\n"
	    "  store.i32 [$a+4], v2 align 4\n"
	    "  v4 = copy.i32 v3\n"
	    "  v5 = copy.i32 v2\n"
	    "  store.i32 [$b+0], v2 align 4\n"
	    "  v6 = load.i32 [$a+0] align 4\n"
	    "  store.i32 [v1+0], v2 align 4\n"
	    "  v7 = load.i32 [$a+0] align 4\n"
	    "  v8 = load.i32 [$b+0] align 4\n"
	    "  store.i32 [$a+8], v2 align 4\n"
	    "  v9 = load.i32 [v1+0] align 4\n"
	    "  v10 = copy.i32 v7\n"
	    "  ret v9\n"
	    "}\n");

	/* Block operations and assembly each give up every known value, so the load after each of them reads memory again. */
	expect_function_text("block operations and assembly",
	    "func $f global (i64 v1, i64 v2, i64 v3, i32 v4) -> i32 {\n"
	    "b0:\n"
	    "  v5 = load.i32 [v1+0] align 4\n"
	    "  memcpy [v2], [v3] size 8 align 8\n"
	    "  v6 = load.i32 [v1+0] align 4\n"
	    "  memset [v2], 0 size 8 align 8\n"
	    "  v7 = load.i32 [v1+0] align 4\n"
	    "  asm \"\" () memory\n"
	    "  v8 = load.i32 [v1+0] align 4\n"
	    "  v9 = load.i32 [v1+0] align 4\n"
	    "  ret v9\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i64 v1, i64 v2, i64 v3, i32 v4) -> i32 {\n"
	    "b0:\n"
	    "  v5 = load.i32 [v1+0] align 4\n"
	    "  memcpy [v2], [v3] size 8 align 8\n"
	    "  v6 = load.i32 [v1+0] align 4\n"
	    "  memset [v2], 0 size 8 align 8\n"
	    "  v7 = load.i32 [v1+0] align 4\n"
	    "  asm \"\" () memory\n"
	    "  v8 = load.i32 [v1+0] align 4\n"
	    "  v9 = copy.i32 v8\n"
	    "  ret v9\n"
	    "}\n");

	/* Each atomic operation and a fence give up every known value. */
	expect_function_text("atomics and fences",
	    "func $f global (i64 v1, i64 v2, i64 v3, i32 v4) -> i32 {\n"
	    "b0:\n"
	    "  v5 = load.i32 [v1+0] align 4\n"
	    "  v6 = atomic.load.i32 [v2] seq_cst\n"
	    "  v7 = load.i32 [v1+0] align 4\n"
	    "  atomic.store.i32 [v2], v4 release\n"
	    "  v8 = load.i32 [v1+0] align 4\n"
	    "  v9 = atomic.rmw.add.i32 [v2], 1 seq_cst\n"
	    "  v10 = load.i32 [v1+0] align 4\n"
	    "  v11 = cmpxchg.i64 [v2], [v3], 9 seq_cst acquire\n"
	    "  v12 = load.i32 [v1+0] align 4\n"
	    "  fence seq_cst\n"
	    "  v13 = load.i32 [v1+0] align 4\n"
	    "  v14 = load.i32 [v1+0] align 4\n"
	    "  ret v14\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i64 v1, i64 v2, i64 v3, i32 v4) -> i32 {\n"
	    "b0:\n"
	    "  v5 = load.i32 [v1+0] align 4\n"
	    "  v6 = atomic.load.i32 [v2] seq_cst\n"
	    "  v7 = load.i32 [v1+0] align 4\n"
	    "  atomic.store.i32 [v2], v4 release\n"
	    "  v8 = load.i32 [v1+0] align 4\n"
	    "  v9 = atomic.rmw.add.i32 [v2], 1 seq_cst\n"
	    "  v10 = load.i32 [v1+0] align 4\n"
	    "  v11 = cmpxchg.i64 [v2], [v3], 9 seq_cst acquire\n"
	    "  v12 = load.i32 [v1+0] align 4\n"
	    "  fence seq_cst\n"
	    "  v13 = load.i32 [v1+0] align 4\n"
	    "  v14 = copy.i32 v13\n"
	    "  ret v14\n"
	    "}\n");

	/* Making room on the stack and restoring it give up every known value. */
	expect_function_text("stack operations",
	    "func $f global (i64 v1, i64 v2, i64 v3, i32 v4) -> i32 {\n"
	    "b0:\n"
	    "  v5 = load.i32 [v1+0] align 4\n"
	    "  v6 = alloca 16 align 16\n"
	    "  v7 = load.i32 [v1+0] align 4\n"
	    "  v8 = stacksave\n"
	    "  stackrestore v8\n"
	    "  v9 = load.i32 [v1+0] align 4\n"
	    "  v10 = load.i32 [v1+0] align 4\n"
	    "  ret v10\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i64 v1, i64 v2, i64 v3, i32 v4) -> i32 {\n"
	    "b0:\n"
	    "  v5 = load.i32 [v1+0] align 4\n"
	    "  v6 = alloca 16 align 16\n"
	    "  v7 = load.i32 [v1+0] align 4\n"
	    "  v8 = stacksave\n"
	    "  stackrestore v8\n"
	    "  v9 = load.i32 [v1+0] align 4\n"
	    "  v10 = copy.i32 v9\n"
	    "  ret v10\n"
	    "}\n");

	/* Each of the variable-argument operations gives up every known value. */
	expect_function_text("variable-argument operations",
	    "func $f global (i64 v1, ...) -> i32 {\n"
	    "  slot s0 size 24 align 8 taken\n"
	    "  slot s1 size 24 align 8 taken\n"
	    "b0:\n"
	    "  v2 = slotaddr s0\n"
	    "  v3 = slotaddr s1\n"
	    "  v4 = load.i32 [v1+0] align 4\n"
	    "  vastart [v2]\n"
	    "  v5 = load.i32 [v1+0] align 4\n"
	    "  v6 = vaarg.i32 [v2]\n"
	    "  v7 = load.i32 [v1+0] align 4\n"
	    "  vacopy [v3], [v2]\n"
	    "  v8 = load.i32 [v1+0] align 4\n"
	    "  vaend [v3]\n"
	    "  v9 = load.i32 [v1+0] align 4\n"
	    "  vaend [v2]\n"
	    "  ret v9\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i64 v1, ...) -> i32 {\n"
	    "  slot s0 size 24 align 8 taken\n"
	    "  slot s1 size 24 align 8 taken\n"
	    "b0:\n"
	    "  v2 = slotaddr s0\n"
	    "  v3 = slotaddr s1\n"
	    "  v4 = load.i32 [v1+0] align 4\n"
	    "  vastart [v2]\n"
	    "  v5 = load.i32 [v1+0] align 4\n"
	    "  v6 = vaarg.i32 [v2]\n"
	    "  v7 = load.i32 [v1+0] align 4\n"
	    "  vacopy [v3], [v2]\n"
	    "  v8 = load.i32 [v1+0] align 4\n"
	    "  vaend [v3]\n"
	    "  v9 = load.i32 [v1+0] align 4\n"
	    "  vaend [v2]\n"
	    "  ret v9\n"
	    "}\n");

	/* Integer comparisons of the same operands under different conditions are different values; only the same condition is shared. */
	expect_function_text("integer conditions",
	    "func $f global (i32 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = icmp.eq.i32 v1, v2\n"
	    "  v4 = icmp.ne.i32 v1, v2\n"
	    "  v5 = icmp.slt.i32 v1, v2\n"
	    "  v6 = icmp.sle.i32 v1, v2\n"
	    "  v7 = icmp.sgt.i32 v1, v2\n"
	    "  v8 = icmp.sge.i32 v1, v2\n"
	    "  v9 = icmp.ult.i32 v1, v2\n"
	    "  v10 = icmp.ule.i32 v1, v2\n"
	    "  v11 = icmp.ugt.i32 v1, v2\n"
	    "  v12 = icmp.uge.i32 v1, v2\n"
	    "  v13 = icmp.ult.i32 v1, v2\n"
	    "  ret v13\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i32 v1, i32 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = icmp.eq.i32 v1, v2\n"
	    "  v4 = icmp.ne.i32 v1, v2\n"
	    "  v5 = icmp.slt.i32 v1, v2\n"
	    "  v6 = icmp.sle.i32 v1, v2\n"
	    "  v7 = icmp.sgt.i32 v1, v2\n"
	    "  v8 = icmp.sge.i32 v1, v2\n"
	    "  v9 = icmp.ult.i32 v1, v2\n"
	    "  v10 = icmp.ule.i32 v1, v2\n"
	    "  v11 = icmp.ugt.i32 v1, v2\n"
	    "  v12 = icmp.uge.i32 v1, v2\n"
	    "  v13 = copy.i32 v9\n"
	    "  ret v13\n"
	    "}\n");

	/* Floating comparisons of the same operands under different conditions are different values; only the same condition is shared. */
	expect_function_text("floating conditions",
	    "func $f global (f64 v1, f64 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = fcmp.feq.f64 v1, v2\n"
	    "  v4 = fcmp.fne.f64 v1, v2\n"
	    "  v5 = fcmp.flt.f64 v1, v2\n"
	    "  v6 = fcmp.fle.f64 v1, v2\n"
	    "  v7 = fcmp.fgt.f64 v1, v2\n"
	    "  v8 = fcmp.fge.f64 v1, v2\n"
	    "  v9 = fcmp.fge.f64 v1, v2\n"
	    "  ret v9\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (f64 v1, f64 v2) -> i32 {\n"
	    "b0:\n"
	    "  v3 = fcmp.feq.f64 v1, v2\n"
	    "  v4 = fcmp.fne.f64 v1, v2\n"
	    "  v5 = fcmp.flt.f64 v1, v2\n"
	    "  v6 = fcmp.fle.f64 v1, v2\n"
	    "  v7 = fcmp.fgt.f64 v1, v2\n"
	    "  v8 = fcmp.fge.f64 v1, v2\n"
	    "  v9 = copy.i32 v8\n"
	    "  ret v9\n"
	    "}\n");

	/* A loop header has two predecessors, so what the entry block knows does not hold there; a block below the loop's exit does. */
	expect_function_text("loop header",
	    "func $f global (i64 v1, i32 v5) -> i32 {\n"
	    "b0:\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  cbr v5, b2, b3\n"
	    "b2:\n"
	    "  store.i32 [v1+0], v5 align 4\n"
	    "  br b1\n"
	    "b3:\n"
	    "  v4 = load.i32 [v1+0] align 4\n"
	    "  ret v4\n"
	    "}\n",
	    PASS_CSE,
	    "func $f global (i64 v1, i32 v5) -> i32 {\n"
	    "b0:\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  cbr v5, b2, b3\n"
	    "b2:\n"
	    "  store.i32 [v1+0], v5 align 4\n"
	    "  br b1\n"
	    "b3:\n"
	    "  v4 = copy.i32 v3\n"
	    "  ret v4\n"
	    "}\n");

	/* The whole pipeline turns a repeated load in the arm of a branch into the first load's register. */
	expect_function_text("pipeline",
	    "func $f global (i64 v1, i32 v5) -> i32 {\n"
	    "b0:\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  cbr v5, b1, b2\n"
	    "b1:\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  v4 = add.i32 v3, 1\n"
	    "  ret v4\n"
	    "b2:\n"
	    "  ret v2\n"
	    "}\n",
	    PASS_ALL,
	    "func $f global (i64 v1, i32 v5) -> i32 {\n"
	    "b0:\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  cbr v5, b1, b2\n"
	    "b1:\n"
	    "  v4 = add.i32 v2, 1\n"
	    "  ret v4\n"
	    "b2:\n"
	    "  ret v2\n"
	    "}\n");

	/* A chain of 3000 blocks is walked without recursion: every block after the first repeats the first block's computation. */
	text = malloc(3000 * 64 + 256);
	CHECK(text != NULL);
	if (text != NULL) {
		length = (size_t)sprintf(text, "func $f global (i32 v1, i32 v2) -> i32 {\nb0:\n  v3 = add.i32 v1, v2\n  br b1\n");
		for (block_number = 1;
		     block_number < 3000;
		     block_number++)
			length += (size_t)sprintf(text + length, "b%u:\n  v%u = add.i32 v1, v2\n  br b%u\n", block_number, 3 + block_number, block_number + 1);

		sprintf(text + length, "b3000:\n  ret v1\n}\n");
		opened = fixture_open(&fixture, &zc_target_x86_64, text, 1);
		if (opened == 0) {
			changes = run_pass(&fixture, PASS_CSE);
			verify_fixture(&fixture);
			CHECK_U64(changes, 2999);
			func = test_func(&fixture, "f");
			if (func != NULL) {
				inst = ir_inst_at(ir_block_at(func, 2999), 0);
				CHECK_I64(inst->op, IR_COPY);
				CHECK_U64(inst->a[0].u.vreg, 3);
			}
		}

		fixture_close(&fixture);
		free(text);
	}
}

/* Checks verify after each pass. */
static void
test_verify_after_each_pass(void)
{
	static const char *const sample_files[] = {
		"arith.ir", "memory.ir", "calls.ir", "varargs.ir", "switch.ir", "data.ir", "floats.ir", "atomics.ir",
		"interp-hello.ir", "interp-fact.ir", "interp-trap.ir"
	};
	static const char *const programs[] = {
		/* A loop with slots, and a switch, written the way the front end writes them. */
		"func $f global (i32 v1) -> i32 {\n"
		"  slot s0 size 4 align 4 local\n"
		"  slot s1 size 4 align 4 local\n"
		"b0:\n"
		"  v2 = slotaddr s0\n"
		"  store.i32 [v2+0], 0 align 4\n"
		"  v3 = slotaddr s1\n"
		"  store.i32 [v3+0], 0 align 4\n"
		"  br b1\n"
		"b1:\n"
		"  v4 = load.i32 [v2+0] align 4\n"
		"  v5 = icmp.slt.i32 v4, v1\n"
		"  cbr v5, b2, b5\n"
		"b2:\n"
		"  v6 = load.i32 [v3+0] align 4\n"
		"  switch.i32 v4 [0: b3, 1: b3, 7: b4] default b4\n"
		"b3:\n"
		"  v7 = add.i32 v6, v4\n"
		"  store.i32 [v3+0], v7 align 4\n"
		"  br b4\n"
		"b4:\n"
		"  br b1\n"
		"b5:\n"
		"  v10 = load.i32 [v3+0] align 4\n"
		"  ret v10\n"
		"}\n",
		/* A function with a promoted float, constants on both sides, an aggregate and a call. */
		"agg A0 size 16 align 8 leaves 0:i64 8:f64\n"
		"declare func $take\n"
		"func $f global (i64 v1, f64 v2) -> f64 {\n"
		"  slot s0 size 8 align 8 local\n"
		"  slot s1 size 16 align 8 taken\n"
		"b0:\n"
		"  v3 = slotaddr s0\n"
		"  store.f64 [v3+0], v2 align 8\n"
		"  v4 = slotaddr s1\n"
		"  call.void $take(blk A0 v4, i64 v1)\n"
		"  v5 = load.f64 [v3+0] align 8\n"
		"  v6 = const.f64 0x4000000000000000\n"
		"  v7 = fmul.f64 v5, v6\n"
		"  v8 = const.i32 3\n"
		"  v10 = add.i32 v8, 4\n"
		"  v11 = sitofp.f64.i32 v10\n"
		"  v12 = fadd.f64 v7, v11\n"
		"  ret v12\n"
		"}\n"
	};
	char *directory;
	char *relative;
	char *path;
	struct zc_buf contents;
	unsigned index;
	int error;

	/* The hand-written programs, with every pass in turn. */
	for (index = 0;
	     index < sizeof(programs) / sizeof(programs[0]);
	     index++)
		verify_all_passes("hand-written program", programs[index], &zc_target_x86_64);

	/* The sample files of tests/ir, which cover every operation. */
	directory = zc_path_dirname(__FILE__);
	relative = zc_path_join(directory, "../ir");
	for (index = 0;
	     index < sizeof(sample_files) / sizeof(sample_files[0]);
	     index++) {
		path = zc_path_join(relative, sample_files[index]);
		zc_buf_init(&contents);
		error = zc_file_read(path, &contents);
		CHECK_I64(error, 0);
		if (error == 0) {
			zc_buf_putc(&contents, 0);
			verify_all_passes(sample_files[index], (const char *)contents.data, &zc_target_x86_64);
			zc_buf_free(&contents);
		}

		free(path);
	}

	free(directory);
	free(relative);
}

/* Checks side effect ops kept. */
static void
test_side_effect_ops_kept(void)
{
	static const enum ir_op effect_ops[] = {
		IR_STACKSAVE, IR_STACKRESTORE, IR_ALLOCA, IR_ATOMIC_LOAD, IR_ATOMIC_STORE, IR_ATOMIC_RMW, IR_CMPXCHG, IR_FENCE,
		IR_MEMCPY, IR_MEMSET, IR_CALL, IR_VASTART, IR_VAARG, IR_VACOPY, IR_VAEND
	};
	static const char *const sample_files[] = { "atomics.ir", "memory.ir", "varargs.ir", "calls.ir" };
	struct fixture before;
	struct fixture after;
	struct ir_func *before_func;
	struct ir_func *after_func;
	struct ir_symbol *symbol;
	char *directory;
	char *relative;
	char *path;
	struct zc_buf contents;
	uint32_t count;
	uint32_t index;
	unsigned file_number;
	unsigned op_number;
	unsigned count_before;
	unsigned count_after;
	int error;
	int opened;
	int after_opened;

	/* The sample files hold the effect operations with their results unused; after the whole pipeline each function has as many of each operation as before. */
	directory = zc_path_dirname(__FILE__);
	relative = zc_path_join(directory, "../ir");
	for (file_number = 0;
	     file_number < sizeof(sample_files) / sizeof(sample_files[0]);
	     file_number++) {
		path = zc_path_join(relative, sample_files[file_number]);
		zc_buf_init(&contents);
		error = zc_file_read(path, &contents);
		CHECK_I64(error, 0);
		if (error != 0) {
			free(path);
			continue;
		}

		zc_buf_putc(&contents, 0);
		after_opened = 0;
		opened = fixture_open(&before, &zc_target_x86_64, (const char *)contents.data, 1);
		if (opened == 0) {
			opened = fixture_open(&after, &zc_target_x86_64, (const char *)contents.data, 1);
			after_opened = 1;
		}

		if (opened == 0) {
			run_pass(&after, PASS_ALL);
			verify_fixture(&after);
			count = ir_symbol_count(&before.module);
			for (index = 0;
			     index < count;
			     index++) {
				symbol = ir_symbol_at(&before.module, index);
				if (symbol->func == NULL)
					continue;

				before_func = symbol->func;
				symbol = ir_symbol_at(&after.module, index);
				after_func = symbol->func;
				for (op_number = 0;
				     op_number < sizeof(effect_ops) / sizeof(effect_ops[0]);
				     op_number++) {
					count_before = count_op(before_func, effect_ops[op_number]);
					count_after = count_op(after_func, effect_ops[op_number]);
					CHECK_U64(count_after, count_before);
					if (count_after != count_before)
						printf("  file %s, function %s, operation %s\n", sample_files[file_number], symbol->name, ir_op_name(effect_ops[op_number]));
				}
			}
		}

		if (after_opened)
			fixture_close(&after);

		fixture_close(&before);
		zc_buf_free(&contents);
		free(path);
	}

	free(directory);
	free(relative);

	/* A slot whose address an atomic operation uses is not promoted, even when the front end claimed it does not escape: nothing in the pass relies on that claim. */
	opened = fixture_open(&before, &zc_target_x86_64,
	    "func $f global () -> i32 {\n"
	    "  slot s0 size 4 align 4 local\n"
	    "b0:\n"
	    "  v1 = slotaddr s0\n"
	    "  store.i32 [v1+0], 1 align 4\n"
	    "  v2 = atomic.rmw.add.i32 [v1], 1 seq_cst\n"
	    "  v3 = load.i32 [v1+0] align 4\n"
	    "  ret v3\n"
	    "}\n", 0);
	if (opened == 0) {
		CHECK_U64(run_pass(&before, PASS_PROMOTE), 0);
		before_func = test_func(&before, "f");
		if (before_func != NULL) {
			CHECK_U64(count_op(before_func, IR_STORE), 1);
			CHECK_U64(count_op(before_func, IR_LOAD), 1);
		}
	}

	fixture_close(&before);

	/* Constants never reach an atomic operand: the value of a read-modify-write stays a register, and the operations stay in order. */
	opened = fixture_open(&before, &zc_target_x86_64,
	    "func $f global (i64 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = const.i32 5\n"
	    "  v3 = atomic.rmw.add.i32 [v1], v2 seq_cst\n"
	    "  atomic.store.i32 [v1], v2 release\n"
	    "  fence acquire\n"
	    "  v4 = stacksave\n"
	    "  stackrestore v4\n"
	    "  ret 0\n"
	    "}\n", 1);
	if (opened == 0) {
		run_pass(&before, PASS_ALL);
		verify_fixture(&before);
		before_func = test_func(&before, "f");
		if (before_func != NULL) {
			CHECK_U64(count_op(before_func, IR_ATOMIC_RMW), 1);
			CHECK_U64(count_op(before_func, IR_ATOMIC_STORE), 1);
			CHECK_U64(count_op(before_func, IR_FENCE), 1);
			CHECK_U64(count_op(before_func, IR_STACKSAVE), 1);
			CHECK_U64(count_op(before_func, IR_STACKRESTORE), 1);
			CHECK_I64(ir_inst_at(ir_block_at(before_func, 0), 1)->a[1].kind, IR_OPD_VREG);
		}
	}

	fixture_close(&before);
}

/*
 * Returns the path of a file of the tree from its place relative to the tree's root; the caller frees it.
 */
static char *
tree_path(
	const char *relative)
{
	char *directory;
	char *joined;
	char *root;

	/* This source file is five directories below the root (userland/base/cc/tests/unit). */
	directory = zc_path_dirname(__FILE__);
	root = zc_path_join(directory, "../../../../..");
	joined = zc_path_join(root, relative);
	free(directory);
	free(root);

	/* The path. */
	return joined;
}

/*
 * Compiles the C file at path for target into the fixture; returns 0 when it compiled without errors.
 *
 * The caller closes the fixture whether or not this succeeded.
 */
static int
fixture_open_c(
	struct fixture *fixture,
	const struct zc_target *target,
	const char *path)
{
	struct fe_options fe_options;
	struct pp_define *define;
	const char **directory;
	int status;

	/* The preprocessor reads the tree's own headers and never the host's. */
	fixture->log = tmpfile();
	zc_diag_init(&fixture->diag, "test_ir_opt", fixture->log);
	ir_module_init(&fixture->module, target, &fixture->diag);
	fixture->libc_dir = tree_path("include/libc");
	fixture->include_dir = tree_path("include");
	pp_options_init(&fixture->pp_options, target);
	fixture->pp_options.standard = PP_STD_C89;
	fixture->pp_options.no_standard_includes = 1;
	directory = zc_vec_push(&fixture->pp_options.system_dirs);
	*directory = fixture->libc_dir;
	directory = zc_vec_push(&fixture->pp_options.system_dirs);
	*directory = fixture->include_dir;

	/* FLT_ROUNDS reads a control register, which the interpreter does not have: it rounds to nearest, whose value is 1. */
	define = zc_vec_push(&fixture->pp_options.defines);
	define->undefine = 0;
	define->text = "__builtin_flt_rounds()=1";

	/* Opens the file; one that cannot be read was reported. */
	fixture->pp = pp_open(&fixture->pp_options, path, &fixture->diag);
	if (fixture->pp == NULL) {
		show_log(fixture->log);
		return -1;
	}

	/* Translates it into the module. */
	fe_options_init(&fe_options);
	status = fe_translate(&fe_options, fixture->pp, &fixture->module, &fixture->diag);
	CHECK_I64(status, 0);
	if (status != 0 || fixture->diag.error_count != 0) {
		show_log(fixture->log);
		return -1;
	}

	/* Succeeded: the file is compiled into the module. */
	return 0;
}

/*
 * Optimizes one of two copies of a program and checks that the two run alike; adds the instruction counts to before_count and after_count.
 *
 * When reparse is not 0, the optimized module is also printed and read back (the text of a program the front end made and one written by hand both do), and the module read back runs like the others.  When no_inline is not 0 the optimized copy is made without the copying of function bodies, so the instruction counts show what the other passes remove.
 */
static void
check_equivalent_pair(
	const char *label,
	struct fixture *plain,
	struct fixture *optimized,
	int expect_exit_zero,
	int reparse,
	int no_inline,
	unsigned long *before_count,
	unsigned long *after_count)
{
	struct fixture again;
	struct ir_interp_result plain_result;
	struct ir_interp_result optimized_result;
	struct ir_interp_result again_result;
	struct ir_symbol *symbol;
	struct zc_buf printed;
	uint32_t count;
	uint32_t index;
	int opened;
	int ran;
	int again_opened;
	int again_ready;

	/* Runs the whole pipeline on one copy. */
	optimized->module.no_inline = no_inline;
	ir_opt_run(&optimized->module, 1);
	verify_fixture(optimized);

	/* Adds up the instructions before and after, to see that the passes did something. */
	count = ir_symbol_count(&plain->module);
	for (index = 0;
	     index < count;
	     index++) {
		symbol = ir_symbol_at(&plain->module, index);
		if (symbol->func != NULL)
			*before_count += count_all(symbol->func);

		symbol = ir_symbol_at(&optimized->module, index);
		if (symbol->func != NULL)
			*after_count += count_all(symbol->func);
	}

	/* The optimized module prints and reads back, so the passes leave nothing the text cannot hold. */
	again_opened = 0;
	again_ready = 0;
	if (reparse) {
		zc_buf_init(&printed);
		ir_print(&optimized->module, &printed);
		zc_buf_putc(&printed, 0);
		opened = fixture_open(&again, optimized->module.target, text_of(&printed), 1);
		if (opened != 0)
			printf("  case: %s (the optimized module's text)\n", label);

		again_opened = 1;
		again_ready = (opened == 0);
		zc_buf_free(&printed);
	}

	/* Runs both and compares. */
	ran = run_module(plain, &plain_result);
	if (ran != 0) {
		if (again_opened)
			fixture_close(&again);

		return;
	}

	ran = run_module(optimized, &optimized_result);
	if (ran == 0) {
		expect_same_result(label, &plain_result, &optimized_result);
		if (expect_exit_zero) {
			CHECK_I64(optimized_result.status, IR_INTERP_EXIT);
			CHECK_I64(optimized_result.exit_code, 0);
		}

		ir_interp_result_free(&optimized_result);
	}

	/* The module read back from the text runs like the others. */
	if (again_ready) {
		ran = run_module(&again, &again_result);
		if (ran == 0) {
			expect_same_result(label, &plain_result, &again_result);
			ir_interp_result_free(&again_result);
		}
	}

	if (again_opened)
		fixture_close(&again);

	ir_interp_result_free(&plain_result);
}

/*
 * Reads the program of the text twice and checks that it runs alike without and with the passes.
 */
static void
check_equivalent_text(
	const char *label,
	const char *text,
	const struct zc_target *target,
	unsigned long *before_count,
	unsigned long *after_count)
{
	struct fixture plain;
	struct fixture optimized;
	int opened;
	int optimized_opened;

	/* Reads the program twice: one copy is run as it is, the other after the whole pipeline. */
	optimized_opened = 0;
	opened = fixture_open(&plain, target, text, 1);
	if (opened == 0) {
		opened = fixture_open(&optimized, target, text, 1);
		optimized_opened = 1;
	}

	if (opened == 0)
		check_equivalent_pair(label, &plain, &optimized, 0, 1, 0, before_count, after_count);

	if (optimized_opened)
		fixture_close(&optimized);

	fixture_close(&plain);
}

/*
 * Compiles the C file at path twice and checks that it runs alike without and with the passes, ending with the exit status 0 of a passed conformance program.
 */
static void
check_equivalent_c(
	const char *label,
	const char *path,
	const struct zc_target *target,
	int no_inline,
	unsigned long *before_count,
	unsigned long *after_count)
{
	struct fixture plain;
	struct fixture optimized;
	int opened;
	int optimized_opened;

	/* Compiles the program twice: one copy is run as it is, the other after the whole pipeline. */
	optimized_opened = 0;
	opened = fixture_open_c(&plain, target, path);
	if (opened == 0) {
		opened = fixture_open_c(&optimized, target, path);
		optimized_opened = 1;
	}

	if (opened == 0)
		check_equivalent_pair(label, &plain, &optimized, 1, 1, no_inline, before_count, after_count);

	if (optimized_opened)
		fixture_close(&optimized);

	fixture_close(&plain);
}

/*
 * Tells whether a file name of tests/c90 is a program of one translation unit: a .c file that is not one half of a two-file program.
 */
static int
is_single_program(
	const char *file)
{
	size_t length;

	/* Only C sources are programs. */
	length = strlen(file);
	if (length < 3)
		return 0;

	if (strcmp(file + length - 2, ".c") != 0)
		return 0;

	/* The two halves of a program with two units end in -a.c and -b.c. */
	if (length > 4 && strcmp(file + length - 4, "-a.c") == 0)
		return 0;

	if (length > 4 && strcmp(file + length - 4, "-b.c") == 0)
		return 0;

	/* A program of one unit. */
	return 1;
}

/*
 * Compares two file names for the sort of the program list.
 */
static int
sort_names(
	const void *left,
	const void *right)
{
	const char *const *first;
	const char *const *second;

	/* The names are compared as strings. */
	first = left;
	second = right;
	return strcmp(*first, *second);
}

/* Checks equivalence. */
static void
test_equivalence(void)
{
	static const char *const ir_files[] = { "interp-hello.ir", "interp-fact.ir", "interp-trap.ir" };
	static const struct zc_target *const targets[] = { &zc_target_x86_64, &zc_target_arm64, &zc_target_riscv64 };
	DIR *dir;
	struct dirent *entry;
	struct zc_vec names;
	struct zc_buf contents;
	char **name;
	char *ir_dir;
	char *c90_dir;
	char *path;
	char *copy;
	size_t program_count;
	unsigned long before_count;
	unsigned long after_count;
	unsigned long scratch_before;
	unsigned long scratch_after;
	unsigned long plain_before;
	unsigned long plain_after;
	unsigned index;
	unsigned target_number;
	unsigned round;
	int wanted;
	int error;

	before_count = 0;
	after_count = 0;

	/* The text-form programs of tests/ir that have a main: the same output and end with and without the passes. */
	ir_dir = tree_path("userland/base/cc/tests/ir");
	for (index = 0;
	     index < sizeof(ir_files) / sizeof(ir_files[0]);
	     index++) {
		path = zc_path_join(ir_dir, ir_files[index]);
		zc_buf_init(&contents);
		error = zc_file_read(path, &contents);
		CHECK_I64(error, 0);
		if (error == 0) {
			zc_buf_putc(&contents, 0);
			check_equivalent_text(ir_files[index], (const char *)contents.data, &zc_target_x86_64, &before_count, &after_count);
			zc_buf_free(&contents);
		}

		free(path);
	}

	free(ir_dir);

	/* Lists the single-file programs of the C90 suite (the two-file ones are for the target machines), in name order. */
	c90_dir = tree_path("userland/base/cc/tests/c90");
	zc_vec_init(&names, sizeof(char *));
	dir = opendir(c90_dir);
	CHECK(dir != NULL);
	if (dir != NULL) {
		entry = readdir(dir);
		while (entry != NULL) {
			wanted = is_single_program(entry->d_name);
			if (wanted) {
				copy = zc_xstrdup(entry->d_name);
				name = zc_vec_push(&names);
				*name = copy;
			}

			entry = readdir(dir);
		}

		closedir(dir);
	}

	program_count = names.count;
	if (program_count != 0)
		qsort(names.items, program_count, sizeof(char *), sort_names);

	/* The conformance programs found: 55 single-file programs. */
	CHECK_U64(program_count, 55);

	/* Each program for each target: compiled, printed, then run both ways and compared; a program exits 0 when its checks pass.  The first round optimizes without copying function bodies and counts the instructions; the second copies them, compares the runs and counts apart, since a copy adds instructions. */
	plain_before = before_count;
	plain_after = after_count;
	scratch_before = 0;
	scratch_after = 0;
	for (round = 0;
	     round < 2;
	     round++) {
		for (target_number = 0;
		     target_number < 3;
		     target_number++) {
			for (index = 0;
			     index < program_count;
			     index++) {
				name = zc_vec_at(&names, index);
				path = zc_path_join(c90_dir, *name);
				if (round == 0)
					check_equivalent_c(*name, path, targets[target_number], 1, &before_count, &after_count);
				else
					check_equivalent_c(*name, path, targets[target_number], 0, &scratch_before, &scratch_after);

				free(path);
			}
		}
	}

	/* The passes do remove instructions: the optimized programs are at least a tenth smaller in total. */
	CHECK(after_count < before_count);
	CHECK(after_count * 10 < before_count * 9);

	/*
	 * The copying starts from the same programs, and the passes after it
	 * keep the copies small.  A global function stays when it is copied, so
	 * the conformance programs nearly double (1.87 times); without the
	 * passes after the copying they grow four times, and without the release
	 * of the slots whose address went into a copy 1.94 times.
	 */
	plain_before = before_count - plain_before;
	plain_after = after_count - plain_after;
	printf("  c90 instructions: %lu before, %lu without copies, %lu with copies\n", plain_before, plain_after, scratch_after);
	CHECK_U64(scratch_before, plain_before);
	CHECK(scratch_after * 10 <= plain_after * 19);

	/* Frees the program names. */
	for (index = 0;
	     index < program_count;
	     index++) {
		name = zc_vec_at(&names, index);
		free(*name);
	}

	zc_vec_free(&names);
	free(c90_dir);
}

/*
 * Reads text and runs it, which must end with expected_exit; makes a second copy, sets the module flags on it, runs the whole pipeline over it, and checks that it runs alike.  Returns 0 and leaves the optimized copy open in after, or -1 with after not open.
 */
static int
open_inlined(
	const char *label,
	const char *text,
	int may_be_shared,
	int no_inline,
	int expected_exit,
	struct fixture *after)
{
	struct fixture before;
	struct ir_interp_result before_result;
	struct ir_interp_result after_result;
	int opened;
	int ran_before;
	int ran_after;

	/* Runs the program as written. */
	opened = fixture_open(&before, &zc_target_x86_64, text, 1);
	if (opened != 0) {
		fixture_close(&before);
		return -1;
	}

	ran_before = run_module(&before, &before_result);
	if (ran_before == 0) {
		CHECK_I64(before_result.status, IR_INTERP_EXIT);
		CHECK_I64(before_result.exit_code, expected_exit);
	}

	/* Reads it again and optimizes it as the compiler does. */
	opened = fixture_open(after, &zc_target_x86_64, text, 1);
	if (opened != 0) {
		fixture_close(after);
		if (ran_before == 0)
			ir_interp_result_free(&before_result);

		fixture_close(&before);
		return -1;
	}

	after->module.may_be_shared = may_be_shared;
	after->module.no_inline = no_inline;
	run_pass(after, PASS_ALL);
	verify_fixture(after);

	/* The two runs end alike. */
	ran_after = run_module(after, &after_result);
	if (ran_before == 0 && ran_after == 0)
		expect_same_result(label, &before_result, &after_result);

	if (ran_after == 0)
		ir_interp_result_free(&after_result);

	if (ran_before == 0)
		ir_interp_result_free(&before_result);

	fixture_close(&before);
	return 0;
}

/*
 * Returns how many calls the function name holds after the pipeline, or 1000000 when there is no such function.
 */
static unsigned
calls_in(
	struct fixture *fixture,
	const char *name)
{
	struct ir_func *func;

	func = test_func(fixture, name);
	if (func == NULL)
		return 1000000;

	return count_op(func, IR_CALL);
}

/*
 * Returns the symbol the first call of a function names, or IR_NONE when it has no direct call.
 */
static uint32_t
first_callee(
	struct fixture *fixture,
	const char *name)
{
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;

	func = test_func(fixture, name);
	if (func == NULL)
		return IR_NONE;

	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op == IR_CALL && inst->call->callee.kind == IR_OPD_GLOBAL)
				return inst->call->callee.u.global.symbol;
		}
	}

	return IR_NONE;
}

/*
 * Writes a function of one i32 parameter that applies op with the constants 1, 2, ... count one after the other to it and returns the result; returns the length written.
 */
static size_t
chain_function(
	char *out,
	const char *name,
	const char *words,
	const char *op,
	unsigned count)
{
	size_t length;
	unsigned step;

	length = (size_t)sprintf(out, "func $%s %s (i32 v1) -> i32 {\nb0:\n", name, words);
	for (step = 1;
	     step <= count;
	     step++)
		length += (size_t)sprintf(out + length, "  v%u = %s.i32 v%u, %u\n", step + 1, op, step, step);

	length += (size_t)sprintf(out + length, "  ret v%u\n}\n", count + 1);
	return length;
}

/*
 * Writes a main that calls $g(i32 0), $g(i32 1), ... in a loop below bound and returns the sum of the results; returns the length written.
 */
static size_t
loop_main(
	char *out,
	unsigned bound)
{
	return (size_t)sprintf(out,
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 0\n"
	    "  v2 = const.i32 0\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v3 = icmp.slt.i32 v1, %u\n"
	    "  cbr v3, b2, b3\n"
	    "b2:\n"
	    "  v4 = call.i32 $g(i32 v1)\n"
	    "  v2 = add.i32 v2, v4\n"
	    "  v1 = add.i32 v1, 1\n"
	    "  br b1\n"
	    "b3:\n"
	    "  ret v2\n"
	    "}\n", bound);
}

/* Checks the copying of function bodies into their callers. */
static void
test_inline(void)
{
	static const char g_double[] =
	    "func $g local (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = mul.i32 v1, 2\n"
	    "  ret v2\n"
	    "}\n";
	static const char main_once[] =
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = call.i32 $g(i32 21)\n"
	    "  ret v1\n"
	    "}\n";
	static const char h_store[] =
	    "func $h global noinline (i64 v1) -> void {\n"
	    "b0:\n"
	    "  store.i32 [v1+0], 9 align 4\n"
	    "  ret\n"
	    "}\n";
	static const char main_twice[] =
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = call.i32 $g(i32 1)\n"
	    "  v2 = call.i32 $g(i32 2)\n"
	    "  v3 = add.i32 v1, v2\n"
	    "  ret v3\n"
	    "}\n";
	static const char *const excluded_callees[] = {
		"func $g local returnstwice (i32 v1) -> i32 {\nb0:\n  v2 = mul.i32 v1, 2\n  ret v2\n}\n",
		"func $g local saves_all (i32 v1) -> i32 {\nb0:\n  v2 = mul.i32 v1, 2\n  ret v2\n}\n",
		"func $g local section \".text.g\" (i32 v1) -> i32 {\nb0:\n  v2 = mul.i32 v1, 2\n  ret v2\n}\n",
		"func $g local (i32 v1) -> i32 {\nb0:\n  v2 = stacksave\n  stackrestore v2\n  v3 = mul.i32 v1, 2\n  ret v3\n}\n",
		"func $g local (i32 v1) -> i32 {\nb0:\n  v2 = frameaddr\n  v3 = mul.i32 v1, 2\n  ret v3\n}\n",
		"func $g local (i32 v1) -> i32 {\nb0:\n  v2 = retaddr\n  v3 = mul.i32 v1, 2\n  ret v3\n}\n"
	};
	static const char *const mismatched_calls[] = {
		"func $main global () -> i32 {\nb0:\n  v1 = call.i32 $g(i64 21)\n  ret v1\n}\n",
		"func $main global () -> i32 {\nb0:\n  v1 = call.i32 $g(i32 21) unprototyped\n  ret v1\n}\n"
	};
	struct fixture fixture;
	struct fixture other;
	struct ir_func *func;
	char text[8192];
	char *big;
	size_t length;
	size_t big_size;
	uint32_t number;
	unsigned bad;
	unsigned index;
	unsigned expected;
	int opened;
	int other_opened;

	/* I1: a small local function is copied, and the function nobody calls any more is dropped: not written, its body gone. */
	sprintf(text, "%s%s", g_double, main_once);
	opened = open_inlined("small", text, 0, 0, 42, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 0);
		number = ir_symbol_find(&fixture.module, "g");
		CHECK(number != IR_NONE);
		if (number != IR_NONE) {
			CHECK_I64(ir_symbol_at(&fixture.module, number)->discardable, 1);
			CHECK(ir_symbol_at(&fixture.module, number)->func == NULL);
			CHECK_I64(ir_symbol_at(&fixture.module, number)->defined, 0);
		}

		fixture_close(&fixture);
	}

	/* I2: noinline keeps the call. */
	sprintf(text, "%s%s", "func $g local noinline (i32 v1) -> i32 {\nb0:\n  v2 = mul.i32 v1, 2\n  ret v2\n}\n", main_once);
	opened = open_inlined("noinline", text, 0, 0, 42, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 1);
		fixture_close(&fixture);
	}

	/* I22: so does -fno-inline. */
	sprintf(text, "%s%s", g_double, main_once);
	opened = open_inlined("no_inline", text, 0, 1, 42, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 1);
		fixture_close(&fixture);
	}

	/* I3: the call a function makes to itself stays, in the function and in the copy. */
	opened = open_inlined("recursion",
	    "func $g local (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = icmp.eq.i32 v1, 0\n"
	    "  cbr v2, b1, b2\n"
	    "b1:\n"
	    "  ret 1\n"
	    "b2:\n"
	    "  v3 = sub.i32 v1, 1\n"
	    "  v4 = call.i32 $g(i32 v3)\n"
	    "  v5 = mul.i32 v1, v4\n"
	    "  ret v5\n"
	    "}\n"
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = call.i32 $g(i32 5)\n"
	    "  ret v1\n"
	    "}\n", 0, 0, 120, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "g"), 1);
		CHECK_U64(calls_in(&fixture, "main"), 1);
		fixture_close(&fixture);
	}

	/* I4: a variadic function is not copied. */
	opened = open_inlined("variadic",
	    "func $g local (i32 v1, ...) -> i32 {\n"
	    "b0:\n"
	    "  ret v1\n"
	    "}\n"
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = call.i32 $g(i32 1, i32 2) fixed 1 variadic\n"
	    "  ret v1\n"
	    "}\n", 0, 0, 1, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 1);
		fixture_close(&fixture);
	}

	/* I5: a weak function may be replaced at link time. */
	sprintf(text, "%s%s", "func $g global weak (i32 v1) -> i32 {\nb0:\n  v2 = mul.i32 v1, 2\n  ret v2\n}\n", main_once);
	opened = open_inlined("weak", text, 0, 0, 42, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 1);
		fixture_close(&fixture);
	}

	/* I6: in an object that may be shared, a global function with default visibility may be replaced by another module. */
	sprintf(text, "%s%s", "func $g global (i32 v1) -> i32 {\nb0:\n  v2 = mul.i32 v1, 2\n  ret v2\n}\n", main_once);
	opened = open_inlined("shared", text, 1, 0, 42, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 1);
		fixture_close(&fixture);
	}

	opened = open_inlined("not shared", text, 0, 0, 42, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 0);
		CHECK_I64(ir_symbol_at(&fixture.module, ir_symbol_find(&fixture.module, "g"))->discardable, 0);
		fixture_close(&fixture);
	}

	/* I7: always_inline is copied even then. */
	sprintf(text, "%s%s", "func $g global alwaysinline (i32 v1) -> i32 {\nb0:\n  v2 = mul.i32 v1, 2\n  ret v2\n}\n", main_once);
	opened = open_inlined("always", text, 1, 0, 42, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 0);
		fixture_close(&fixture);
	}

	/* I8: a function that allocates stack is not copied. */
	sprintf(text, "%s%s", "func $g local (i32 v1) -> i32 {\nb0:\n  v2 = alloca 16 align 8\n  v3 = add.i32 v1, 1\n  ret v3\n}\n", "func $main global () -> i32 {\nb0:\n  v1 = call.i32 $g(i32 41)\n  ret v1\n}\n");
	opened = open_inlined("alloca", text, 0, 0, 42, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 1);
		fixture_close(&fixture);
	}

	/* I9: a function that calls setjmp takes no copies. */
	sprintf(text, "%s%s", g_double,
	    "func $main global returnstwice () -> i32 {\nb0:\n  v1 = call.i32 $g(i32 21)\n  ret v1\n}\n");
	opened = open_inlined("returns twice", text, 0, 0, 42, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 1);
		fixture_close(&fixture);
	}

	/* I10: a global function of cost 51 is too big for the small limit, and global, so it is not the single call either. */
	length = chain_function(text, "g", "global", "xor", 50);
	sprintf(text + length,
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = call.i32 $g(i32 1)\n"
	    "  v2 = call.i32 $g(i32 2)\n"
	    "  v3 = add.i32 v1, v2\n"
	    "  ret v3\n"
	    "}\n");
	opened = open_inlined("big global", text, 0, 0, 99, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 2);
		CHECK_I64(ir_symbol_at(&fixture.module, ir_symbol_find(&fixture.module, "g"))->discardable, 0);
		fixture_close(&fixture);
	}

	/* I12: a function declared inline may be as big as 80. */
	length = chain_function(text, "g", "global inlinehint", "xor", 50);
	sprintf(text + length,
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = call.i32 $g(i32 1)\n"
	    "  v2 = call.i32 $g(i32 2)\n"
	    "  v3 = add.i32 v1, v2\n"
	    "  ret v3\n"
	    "}\n");
	opened = open_inlined("hinted", text, 0, 0, 99, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 0);
		fixture_close(&fixture);
	}

	/* I11: a big local function called once is copied wherever it is called. */
	length = chain_function(text, "g", "local", "xor", 50);
	sprintf(text + length,
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = call.i32 $g(i32 1)\n"
	    "  ret v1\n"
	    "}\n");
	opened = open_inlined("single", text, 0, 0, 50, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 0);
		CHECK_I64(ir_symbol_at(&fixture.module, ir_symbol_find(&fixture.module, "g"))->discardable, 1);
		fixture_close(&fixture);
	}

	/* I13 and I14: a function of cost 20 called from 700 places is not copied (20 times 700 is above 12000); one of cost 10 is (it is tiny). */
	big_size = 700 * 96 + 4096;
	big = malloc(big_size);
	CHECK(big != NULL);
	if (big != NULL) {
		for (index = 0;
		     index < 2;
		     index++) {
			length = chain_function(big, "g", "local", "add", index == 0 ? 19 : 9);
			for (number = 0;
			     number < 700;
			     number++)
				length += (size_t)sprintf(big + length,
				    "func $c%u global (i32 v1) -> i32 {\nb0:\n  v2 = call.i32 $g(i32 v1)\n  ret v2\n}\n", (unsigned)number);

			sprintf(big + length,
			    "func $main global () -> i32 {\nb0:\n  v1 = call.i32 $c0(i32 3)\n  ret v1\n}\n");
			opened = open_inlined(index == 0 ? "spread" : "tiny", big, 0, 0, index == 0 ? 193 : 48, &fixture);
			if (opened == 0) {
				bad = 0;
				for (number = 0;
				     number < 700;
				     number++) {
					sprintf(text, "c%u", (unsigned)number);
					if (calls_in(&fixture, text) != (index == 0 ? 1U : 0U))
						bad++;
				}

				CHECK_U64(bad, 0);
				fixture_close(&fixture);
			}
		}

		free(big);
	}

	/* I15: a slot whose address goes to a function that is copied is not in memory any more (g is global so that its body stays to be looked at). */
	opened = open_inlined("slot through a copy",
	    "func $h local (i64 v1) -> void {\n"
	    "b0:\n"
	    "  store.i32 [v1+0], 9 align 4\n"
	    "  ret\n"
	    "}\n"
	    "func $g global () -> i32 {\n"
	    "  slot s0 size 4 align 4 taken\n"
	    "b0:\n"
	    "  v1 = slotaddr s0\n"
	    "  call.void $h(i64 v1)\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  ret v2\n"
	    "}\n"
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = call.i32 $g()\n"
	    "  ret v1\n"
	    "}\n", 0, 0, 9, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "g"), 0);
		CHECK_U64(count_op(test_func(&fixture, "g"), IR_LOAD), 0);
		CHECK_U64(count_op(test_func(&fixture, "g"), IR_STORE), 0);
		fixture_close(&fixture);
	}

	/* I16: the caller's slot whose address is passed to a function that is copied is released too. */
	opened = open_inlined("caller slot",
	    "func $g global (i64 v1) -> void {\n"
	    "b0:\n"
	    "  store.i32 [v1+0], 5 align 4\n"
	    "  ret\n"
	    "}\n"
	    "func $main global () -> i32 {\n"
	    "  slot s0 size 4 align 4 taken\n"
	    "b0:\n"
	    "  v1 = slotaddr s0\n"
	    "  call.void $g(i64 v1)\n"
	    "  v2 = load.i32 [v1+0] align 4\n"
	    "  ret v2\n"
	    "}\n", 0, 0, 5, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 0);
		CHECK_U64(count_op(test_func(&fixture, "main"), IR_LOAD), 0);
		/* Promotion took the slot away, or at least it no longer escapes. */
		CHECK(test_func(&fixture, "main")->slots.count == 0 || ir_slot_at(test_func(&fixture, "main"), 0)->address_taken == 0);
		fixture_close(&fixture);
	}

	/* I17: a function with no value is copied. */
	opened = open_inlined("void",
	    "func $g local () -> void {\n"
	    "b0:\n"
	    "  ret\n"
	    "}\n"
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  call.void $g()\n"
	    "  ret 7\n"
	    "}\n", 0, 0, 7, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 0);
		fixture_close(&fixture);
	}

	/* I18: a switch of the copied function is moved to the new blocks: 10 + 20 + 30 + 40. */
	length = (size_t)sprintf(text,
	    "func $g local (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  switch.i32 v1 [0: b1, 1: b2, 2: b3] default b4\n"
	    "b1:\n"
	    "  ret 10\n"
	    "b2:\n"
	    "  ret 20\n"
	    "b3:\n"
	    "  ret 30\n"
	    "b4:\n"
	    "  ret 40\n"
	    "}\n");
	loop_main(text + length, 4);
	opened = open_inlined("switch", text, 0, 0, 100, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 0);
		fixture_close(&fixture);
	}

	/* I19: a function with two returns: 5 times 1, then 6 + 7 + 8. */
	length = (size_t)sprintf(text,
	    "func $g local (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = icmp.slt.i32 v1, 5\n"
	    "  cbr v2, b1, b2\n"
	    "b1:\n"
	    "  ret 1\n"
	    "b2:\n"
	    "  v3 = add.i32 v1, 1\n"
	    "  ret v3\n"
	    "}\n");
	loop_main(text + length, 8);
	opened = open_inlined("two returns", text, 0, 0, 26, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 0);
		fixture_close(&fixture);
	}

	/* I20: two calls in one block with an instruction between: g(3) is 6, g(7) is 14. */
	sprintf(text, "%s%s", g_double,
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = call.i32 $g(i32 3)\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  v3 = call.i32 $g(i32 v2)\n"
	    "  ret v3\n"
	    "}\n");
	opened = open_inlined("two calls", text, 0, 0, 14, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 0);
		fixture_close(&fixture);
	}

	/* I21: a chain of small functions is copied from the end: h is 5, g is 10, f is 13. */
	opened = open_inlined("chain",
	    "func $h local (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  ret v2\n"
	    "}\n"
	    "func $g local (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = call.i32 $h(i32 v1)\n"
	    "  v3 = mul.i32 v2, 2\n"
	    "  ret v3\n"
	    "}\n"
	    "func $f local (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = call.i32 $g(i32 v1)\n"
	    "  v3 = add.i32 v2, 3\n"
	    "  ret v3\n"
	    "}\n"
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = call.i32 $f(i32 4)\n"
	    "  ret v1\n"
	    "}\n", 0, 0, 13, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 0);
		fixture_close(&fixture);
	}

	/* I23: functions that call each other are one component, and neither is copied into the other. */
	opened = open_inlined("mutual recursion",
	    "declare func $g\n"
	    "func $f local (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = icmp.eq.i32 v1, 0\n"
	    "  cbr v2, b1, b2\n"
	    "b1:\n"
	    "  ret 0\n"
	    "b2:\n"
	    "  v3 = sub.i32 v1, 1\n"
	    "  v4 = call.i32 $g(i32 v3)\n"
	    "  v5 = add.i32 v4, 1\n"
	    "  ret v5\n"
	    "}\n"
	    "func $g local (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = icmp.eq.i32 v1, 0\n"
	    "  cbr v2, b1, b2\n"
	    "b1:\n"
	    "  ret 0\n"
	    "b2:\n"
	    "  v3 = sub.i32 v1, 1\n"
	    "  v4 = call.i32 $f(i32 v3)\n"
	    "  v5 = add.i32 v4, 1\n"
	    "  ret v5\n"
	    "}\n"
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = call.i32 $f(i32 6)\n"
	    "  ret v1\n"
	    "}\n", 0, 0, 6, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "f"), 1);
		CHECK_U64(calls_in(&fixture, "g"), 1);
		CHECK_U64(first_callee(&fixture, "f"), ir_symbol_find(&fixture.module, "g"));
		CHECK_U64(first_callee(&fixture, "g"), ir_symbol_find(&fixture.module, "f"));
		fixture_close(&fixture);
	}

	/* I24: a callee that calls setjmp, saves every register, has a section of its own or saves the stack pointer is not copied. */
	for (index = 0;
	     index < sizeof(excluded_callees) / sizeof(excluded_callees[0]);
	     index++) {
		sprintf(text, "%s%s", excluded_callees[index], main_once);
		opened = open_inlined("excluded callee", text, 0, 0, 42, &fixture);
		if (opened == 0) {
			CHECK_U64(calls_in(&fixture, "main"), 1);
			fixture_close(&fixture);
		}
	}

	/* I25: a call whose argument has another type than the parameter, or that has no prototype, is not copied. */
	for (index = 0;
	     index < sizeof(mismatched_calls) / sizeof(mismatched_calls[0]);
	     index++) {
		sprintf(text, "%s%s", g_double, mismatched_calls[index]);
		opened = open_inlined("mismatched call", text, 0, 0, 42, &fixture);
		if (opened == 0) {
			CHECK_U64(calls_in(&fixture, "main"), 1);
			fixture_close(&fixture);
		}
	}

	/* I26: a function marked to be kept is not the single call (and cost 51 is too big for the small limit), and it stays. */
	length = chain_function(text, "g", "local keep", "xor", 50);
	sprintf(text + length, "%s", main_once);
	expected = 21;
	for (number = 1;
	     number <= 50;
	     number++)
		expected ^= (unsigned)number;

	opened = open_inlined("kept", text, 0, 0, (int)expected, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 1);
		CHECK(test_func(&fixture, "g") != NULL);
		fixture_close(&fixture);
	}

	/* I27: the two copies of one callee in one caller share its slot of 64 bytes. */
	sprintf(text, "%s%s%s", h_store,
	    "func $g local (i32 v1) -> i32 {\n"
	    "  slot s0 size 64 align 8 taken\n"
	    "b0:\n"
	    "  v2 = slotaddr s0\n"
	    "  call.void $h(i64 v2)\n"
	    "  v3 = load.i32 [v2+0] align 4\n"
	    "  v4 = add.i32 v3, v1\n"
	    "  ret v4\n"
	    "}\n", main_twice);
	opened = open_inlined("shared slots", text, 0, 0, 21, &fixture);
	if (opened == 0) {
		func = test_func(&fixture, "main");
		CHECK_U64(first_callee(&fixture, "main"), ir_symbol_find(&fixture.module, "h"));
		CHECK_U64(func->slots.count, 1);
		if (func->slots.count == 1)
			CHECK_U64(ir_slot_at(func, 0)->size, 64);

		fixture_close(&fixture);
	}

	/* I28: a callee with a slot of 4096 bytes would take the frame of a caller of none past 256 bytes, so it is not copied; always_inline is copied all the same. */
	for (index = 0;
	     index < 2;
	     index++) {
		sprintf(text, "%sfunc $g local%s (i32 v1) -> i32 {\n%s%s", h_store, index == 0 ? "" : " alwaysinline",
		    "  slot s0 size 4096 align 8 taken\n"
		    "b0:\n"
		    "  v2 = slotaddr s0\n"
		    "  call.void $h(i64 v2)\n"
		    "  v3 = load.i32 [v2+0] align 4\n"
		    "  v4 = add.i32 v3, v1\n"
		    "  ret v4\n"
		    "}\n", main_twice);
		opened = open_inlined(index == 0 ? "large frame" : "large frame, always_inline", text, 0, 0, 21, &fixture);
		if (opened == 0) {
			func = test_func(&fixture, "main");
			if (index == 0) {
				CHECK_U64(first_callee(&fixture, "main"), ir_symbol_find(&fixture.module, "g"));
				CHECK_U64(func->slots.count, 0);
			} else {
				CHECK_U64(first_callee(&fixture, "main"), ir_symbol_find(&fixture.module, "h"));
				CHECK_U64(func->slots.count, 1);
			}

			fixture_close(&fixture);
		}
	}

	/*
	 * I29: in a chain of local functions f0 to f10 of cost 46 and more, each
	 * calling the one before once, each single call is copied while the
	 * copies nest at most 8 deep: f8 holds the copies of f7 to f0, f9 keeps
	 * its call of f8, and f10 and main take the copies of f9 and f10.
	 */
	big_size = 11 * 1600 + 4096;
	big = malloc(big_size);
	CHECK(big != NULL);
	if (big != NULL) {
		length = 0;
		for (number = 0;
		     number <= 10;
		     number++) {
			length += (size_t)sprintf(big + length, "func $f%u local (i32 v1) -> i32 {\nb0:\n", (unsigned)number);
			if (number == 0)
				length += (size_t)sprintf(big + length, "  v2 = copy.i32 v1\n");
			else
				length += (size_t)sprintf(big + length, "  v2 = call.i32 $f%u(i32 v1)\n", (unsigned)number - 1);

			for (index = 1;
			     index <= 45;
			     index++)
				length += (size_t)sprintf(big + length, "  v%u = xor.i32 v%u, %u\n", index + 2, index + 1, index);

			length += (size_t)sprintf(big + length, "  ret v47\n}\n");
		}

		sprintf(big + length, "func $main global () -> i32 {\nb0:\n  v1 = call.i32 $f10(i32 21)\n  ret v1\n}\n");
		expected = 21;
		for (number = 0;
		     number <= 10;
		     number++) {
			for (index = 1;
			     index <= 45;
			     index++)
				expected ^= index;
		}

		opened = open_inlined("nested single calls", big, 0, 0, (int)expected, &fixture);
		if (opened == 0) {
			CHECK_U64(calls_in(&fixture, "main"), 1);
			CHECK_U64(first_callee(&fixture, "main"), ir_symbol_find(&fixture.module, "f8"));
			CHECK_U64(calls_in(&fixture, "f8"), 0);
			fixture_close(&fixture);
		}

		free(big);
	}

	/* I31: a local function with the name of a function of the target's runtime is copied but stays, since a back end may call it by name. */
	opened = open_inlined("runtime name",
	    "func $memcpy local (i32 v1) -> i32 {\n"
	    "b0:\n"
	    "  v2 = add.i32 v1, 1\n"
	    "  ret v2\n"
	    "}\n"
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = call.i32 $memcpy(i32 41)\n"
	    "  ret v1\n"
	    "}\n", 0, 0, 42, &fixture);
	if (opened == 0) {
		CHECK_U64(calls_in(&fixture, "main"), 0);
		number = ir_symbol_find(&fixture.module, "memcpy");
		CHECK(number != IR_NONE);
		/* The body stays (the text reader leaves a runtime name discardable, so the mark is checked through the cc program in test_inline_chain). */
		if (number != IR_NONE) {
			CHECK(ir_symbol_at(&fixture.module, number)->func != NULL);
			CHECK_I64(ir_symbol_at(&fixture.module, number)->defined, 1);
		}

		fixture_close(&fixture);
	}

	/* I30: a program with no call to copy has the same instructions with and without the copying. */
	sprintf(text, "%s%s", "func $g local noinline (i32 v1) -> i32 {\nb0:\n  v2 = mul.i32 v1, 2\n  ret v2\n}\n", main_once);
	opened = open_inlined("nothing to copy", text, 0, 0, 42, &fixture);
	other_opened = open_inlined("nothing to copy, no_inline", text, 0, 1, 42, &other);
	if (opened == 0 && other_opened == 0) {
		CHECK_U64(count_all(test_func(&fixture, "main")), count_all(test_func(&other, "main")));
		CHECK_U64(count_all(test_func(&fixture, "g")), count_all(test_func(&other, "g")));
	}

	if (opened == 0)
		fixture_close(&fixture);

	if (other_opened == 0)
		fixture_close(&other);
}

/* Checks the passes that the copying of function bodies relies on, on shapes the front end makes. */
static void
test_inline_support(void)
{
	/* A chain of two copies in a loop, read while the first register moves on: m and u are the old value of i. */
	expect_pass_keeps_meaning("two-step chain in a loop",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 0\n"
	    "  v2 = const.i32 0\n"
	    "  v3 = const.i32 0\n"
	    "  v4 = const.i32 0\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v5 = icmp.slt.i32 v1, 10\n"
	    "  cbr v5, b2, b3\n"
	    "b2:\n"
	    "  v3 = copy.i32 v1\n"
	    "  v4 = copy.i32 v3\n"
	    "  v1 = add.i32 v1, 1\n"
	    "  v2 = add.i32 v2, v4\n"
	    "  v2 = add.i32 v2, v3\n"
	    "  br b1\n"
	    "b3:\n"
	    "  ret v2\n"
	    "}\n",
	    PASS_SINGLE, 90);
	expect_pass_keeps_meaning("two-step chain in a loop, all passes",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 0\n"
	    "  v2 = const.i32 0\n"
	    "  v3 = const.i32 0\n"
	    "  v4 = const.i32 0\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v5 = icmp.slt.i32 v1, 10\n"
	    "  cbr v5, b2, b3\n"
	    "b2:\n"
	    "  v3 = copy.i32 v1\n"
	    "  v4 = copy.i32 v3\n"
	    "  v1 = add.i32 v1, 1\n"
	    "  v2 = add.i32 v2, v4\n"
	    "  v2 = add.i32 v2, v3\n"
	    "  br b1\n"
	    "b3:\n"
	    "  ret v2\n"
	    "}\n",
	    PASS_ALL, 90);

	/* A chain whose first link is a constant: both copies read 5. */
	expect_pass_keeps_meaning("chain from a constant",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 5\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v2 = copy.i32 v1\n"
	    "  v3 = copy.i32 v2\n"
	    "  br b2\n"
	    "b2:\n"
	    "  v4 = add.i32 v3, v2\n"
	    "  ret v4\n"
	    "}\n",
	    PASS_SINGLE, 10);

	/* A branch on a register that the test block itself branches back from: the constant 0 sends the first visit out. */
	expect_pass_keeps_meaning("branch back to the test block",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 0\n"
	    "  br b1\n"
	    "b1:\n"
	    "  cbr v1, b1, b2\n"
	    "b2:\n"
	    "  ret 7\n"
	    "}\n",
	    PASS_THREAD, 7);

	/* The two-instruction form, with the tested value read beyond the branch: t is 1 on the way to b2 and 0 on the way to b3. */
	expect_pass_keeps_meaning("tested value read later, true side",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 5\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v2 = icmp.ne.i32 v1, 0\n"
	    "  cbr v2, b2, b3\n"
	    "b2:\n"
	    "  ret v2\n"
	    "b3:\n"
	    "  v3 = add.i32 v2, 20\n"
	    "  ret v3\n"
	    "}\n",
	    PASS_THREAD, 1);
	expect_pass_keeps_meaning("tested value read later, false side",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = const.i32 0\n"
	    "  br b1\n"
	    "b1:\n"
	    "  v2 = icmp.ne.i32 v1, 0\n"
	    "  cbr v2, b2, b3\n"
	    "b2:\n"
	    "  ret v2\n"
	    "b3:\n"
	    "  v3 = add.i32 v2, 20\n"
	    "  ret v3\n"
	    "}\n",
	    PASS_THREAD, 20);
}

/*
 * Runs every test of this program and reports the counts.
 */
/*
 * The passes each of three functions is given: the module's set for the
 * functions whose numbers (1, 2 and 3, in symbol order) are in the range, none
 * for the others.  first and last are the range; mask has bit 0 for the first
 * function, bit 1 for the second and bit 2 for the third, set when it gets the
 * set.
 */
static void
expect_range(
	uint32_t first,
	uint32_t last,
	unsigned mask)
{
	static const char program[] =
		"declare func $puts\n"
		"func $one local () -> i32 {\n"
		"b0:\n"
		"  ret 1\n"
		"}\n"
		"func $two local () -> i32 {\n"
		"b0:\n"
		"  ret 2\n"
		"}\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = call.i32 $one()\n"
		"  v2 = call.i32 $two()\n"
		"  v3 = add.i32 v1, v2\n"
		"  ret v3\n"
		"}\n";
	static const char *const names[] = { "one", "two", "main" };
	struct fixture fixture;
	struct ir_func *func;
	uint32_t wanted;
	uint32_t set;
	unsigned number;
	int status;

	/* A module of three bodies; the declaration has none and takes no number. */
	status = fixture_open(&fixture, &zc_target_x86_64, program, 1);
	if (status != 0) {
		fixture_close(&fixture);
		return;
	}

	set = IR_PASS_SLOT_SHARE | IR_PASS_PLACE;
	fixture.module.passes = set;
	fixture.module.opt_first = first;
	fixture.module.opt_last = last;

	/* Level 0 runs no pass, so every body stays while the sets are given. */
	ir_opt_run(&fixture.module, 0);

	for (number = 0; number < 3; number++) {
		func = test_func(&fixture, names[number]);
		if (func == NULL)
			continue;

		wanted = 0;
		if ((mask & (1U << number)) != 0)
			wanted = set;
		if (func->passes != wanted)
			printf("  range %lu-%lu: $%s has %lx, not %lx\n", (unsigned long)first, (unsigned long)last, names[number], (unsigned long)func->passes, (unsigned long)wanted);
		CHECK_U64(func->passes, wanted);
	}

	fixture_close(&fixture);
}

/*
 * Checks the choice of passes: the level's set, the names, the range of
 * functions and that the choice is made at every level.
 */
static void
test_pass_selection(void)
{
	static const struct {
		const char *name;
		uint32_t pass;
	} passes[] = {
		{ "short-branch", IR_PASS_SHORT_BRANCH },
		{ "push-saves", IR_PASS_PUSH_SAVES },
		{ "size-inline", IR_PASS_SIZE_INLINE },
		{ "no-function-align", IR_PASS_NO_FUNCTION_ALIGN },
		{ "slot-share", IR_PASS_SLOT_SHARE },
		{ "const-arith", IR_PASS_CONST_ARITH },
		{ "copy-target", IR_PASS_COPY_TARGET },
		{ "wide-copy", IR_PASS_WIDE_COPY },
		{ "drop-extend", IR_PASS_DROP_EXTEND },
		{ "place", IR_PASS_PLACE },
		{ "address", IR_PASS_ADDRESS },
		{ "fold-load", IR_PASS_FOLD_LOAD },
		{ "loop-test", IR_PASS_LOOP_TEST },
		{ "schedule", IR_PASS_SCHEDULE },
		{ "place-order", IR_PASS_PLACE_ORDER },
		{ "test-branch", IR_PASS_TEST_BRANCH },
		{ "rotate", IR_PASS_ROTATE },
		{ "wide-mul", IR_PASS_WIDE_MUL },
		{ "compress", IR_PASS_COMPRESS }
	};
	size_t index;
	size_t other;

	/* -O0 and -O1 run no pass; -O2 runs the passes for speed and -Os adds those for size. */
	CHECK_U64(ir_passes_for(0, 0), 0);
	CHECK_U64(ir_passes_for(1, 0), 0);
	CHECK_U64(ir_passes_for(2, 0), IR_PASS_SHORT_BRANCH | IR_PASS_PUSH_SAVES | IR_PASS_SLOT_SHARE | IR_PASS_CONST_ARITH | IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND | IR_PASS_PLACE | IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD | IR_PASS_LOOP_TEST | IR_PASS_SCHEDULE | IR_PASS_PLACE_ORDER | IR_PASS_TEST_BRANCH | IR_PASS_ROTATE | IR_PASS_WIDE_MUL | IR_PASS_COMPRESS);
	CHECK_U64(ir_passes_for(2, 1), IR_PASS_SHORT_BRANCH | IR_PASS_PUSH_SAVES | IR_PASS_SLOT_SHARE | IR_PASS_CONST_ARITH | IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND | IR_PASS_PLACE | IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD | IR_PASS_SIZE_INLINE | IR_PASS_NO_FUNCTION_ALIGN | IR_PASS_SCHEDULE | IR_PASS_PLACE_ORDER | IR_PASS_TEST_BRANCH | IR_PASS_ROTATE | IR_PASS_WIDE_MUL | IR_PASS_COMPRESS);

	/* Each name is one bit of its own, and any other word is none. */
	for (index = 0; index < ZC_COUNTOF(passes); index++) {
		CHECK_U64(ir_pass_by_name(passes[index].name), passes[index].pass);
		CHECK(passes[index].pass != 0);
		CHECK_U64(passes[index].pass & (passes[index].pass - 1U), 0);
		for (other = 0; other < index; other++)
			CHECK(passes[other].pass != passes[index].pass);
	}
	CHECK_U64(ir_pass_by_name(""), 0);
	CHECK_U64(ir_pass_by_name("slot"), 0);
	CHECK_U64(ir_pass_by_name("slot-shares"), 0);
	CHECK_U64(ir_pass_by_name("Slot-share"), 0);

	/* The whole module: the default range and ones at or past the ends. */
	expect_range(1, IR_NONE, 7);
	expect_range(1, 3, 7);
	expect_range(0, 3, 7);
	expect_range(0, 1, 1);

	/* One function at a time: the first, the middle and the last. */
	expect_range(1, 1, 1);
	expect_range(2, 2, 2);
	expect_range(3, 3, 4);
	expect_range(2, 3, 6);
	expect_range(1, 2, 3);

	/* Empty ranges: none at 0, above the last function, and reversed ones. */
	expect_range(0, 0, 0);
	expect_range(4, 9, 0);
	expect_range(1, 0, 0);
	expect_range(3, 1, 0);
}

/*
 * Checks that optimizing text at level, with or without the rule that only the general registers are used, turns the function $f into exactly the expected text.
 */
static void
expect_general_regs(
	const char *label,
	const char *text,
	int general_regs,
	int level,
	const char *expected)
{
	struct fixture fixture;
	struct zc_buf printed;
	int opened;

	/* Reads the program. */
	opened = fixture_open(&fixture, &zc_target_x86_64, text, 1);
	if (opened != 0) {
		fixture_close(&fixture);
		return;
	}

	/* Sets the rule, optimizes the module and prints the function. */
	if (general_regs != 0)
		fixture.module.features |= ZC_FEAT_GENERAL_REGS_ONLY;

	ir_opt_run(&fixture.module, level);
	verify_fixture(&fixture);
	print_function(&fixture, "f", &printed);
	CHECK_STR(text_of(&printed), expected);
	if (strcmp(text_of(&printed), expected) != 0)
		printf("  case: %s\n  got:\n%s\n", label, text_of(&printed));

	zc_buf_free(&printed);
	fixture_close(&fixture);
}

/*
 * Checks what the rule that only the general registers are used does with floating constants, at levels 0 and 1.
 */
static void
test_general_regs(void)
{
	/* The bit patterns are IEEE 754: 1.5, 2.5f, 1.0 * 2.0 as an int, -0.0 and -0.0f. */
	static const char stores[] =
		"func $f global (i64 v1) -> void {\n"
		"b0:\n"
		"  v2 = const.f64 0x3ff8000000000000\n"
		"  store.f64 [v1+0], v2 align 8\n"
		"  v3 = const.f32 0x40200000\n"
		"  store.f32 [v1+8], v3 align 4\n"
		"  v4 = const.f64 0x3ff0000000000000\n"
		"  v5 = const.f64 0x4000000000000000\n"
		"  v6 = fmul.f64 v4, v5\n"
		"  v7 = fptosi.i32.f64 v6\n"
		"  store.i32 [v1+12], v7 align 4\n"
		"  v8 = const.f64 0x8000000000000000\n"
		"  store.f64 [v1+16], v8 align 8\n"
		"  v9 = const.f32 0x80000000\n"
		"  store.f32 [v1+24], v9 align 4\n"
		"  ret\n"
		"}\n";
	static const char integers[] =
		"func $f global (i64 v1) -> void {\n"
		"b0:\n"
		"  store.i64 [v1+0], 0x3ff8000000000000 align 8\n"
		"  store.i32 [v1+8], 0x40200000 align 4\n"
		"  store.i32 [v1+12], 2 align 4\n"
		"  store.i64 [v1+16], 0x8000000000000000 align 8\n"
		"  store.i32 [v1+24], 0x80000000 align 4\n"
		"  ret\n"
		"}\n";
	/* A function without a floating value, whose constants stay as they are at level 0. */
	static const char no_float[] =
		"func $f global (i64 v1) -> void {\n"
		"b0:\n"
		"  v2 = const.i32 2\n"
		"  v3 = add.i32 v2, 3\n"
		"  store.i32 [v1+0], v3 align 4\n"
		"  ret\n"
		"}\n";
	/* A floating slot, stored and read back: it must be promoted before its store is made one of an integer. */
	static const char slot[] =
		"func $f global () -> i32 {\n"
		"  slot s0 size 8 align 8 local \"d\"\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  v2 = const.f64 0x4000000000000000\n"
		"  store.f64 [v1+0], v2 align 8\n"
		"  v3 = load.f64 [v1+0] align 8\n"
		"  v4 = fptosi.i32.f64 v3\n"
		"  ret v4\n"
		"}\n";
	static const char slot_folded[] =
		"func $f global () -> i32 {\n"
		"b0:\n"
		"  v4 = const.i32 2\n"
		"  ret v4\n"
		"}\n";
	/* The fold pass alone folds the same operations but keeps every store's type. */
	static const char folded[] =
		"func $f global (i64 v1) -> void {\n"
		"b0:\n"
		"  v2 = const.f64 0x3ff8000000000000\n"
		"  store.f64 [v1+0], v2 align 8\n"
		"  v3 = const.f32 0x40200000\n"
		"  store.f32 [v1+8], v3 align 4\n"
		"  v4 = const.f64 0x3ff0000000000000\n"
		"  v5 = const.f64 0x4000000000000000\n"
		"  v6 = const.f64 0x4000000000000000\n"
		"  v7 = const.i32 2\n"
		"  store.i32 [v1+12], 2 align 4\n"
		"  v8 = const.f64 0x8000000000000000\n"
		"  store.f64 [v1+16], v8 align 8\n"
		"  v9 = const.f32 0x80000000\n"
		"  store.f32 [v1+24], v9 align 4\n"
		"  ret\n"
		"}\n";

	/* The stores become stores of integers at both levels, and the constants go. */
	expect_general_regs("float stores at level 0", stores, 1, 0, integers);
	expect_general_regs("float stores at level 1", stores, 1, 1, integers);

	/* Without the rule, level 0 keeps the program. */
	expect_general_regs("float stores without the rule", stores, 0, 0, stores);

	/* A function without a floating value is not changed by the rule. */
	expect_general_regs("no float", no_float, 1, 0, no_float);

	/* The slot is promoted with the rule as without it. */
	expect_general_regs("float slot", slot, 0, 1, slot_folded);
	expect_general_regs("float slot with the rule", slot, 1, 1, slot_folded);

	/* The fold pass by itself keeps the type of a store. */
	expect_function_text("fold alone keeps float stores", stores, PASS_FOLD, folded);
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_simplify_unreachable();
	test_simplify_const_branch();
	test_simplify_thread_and_merge();
	test_promote_basic();
	test_promote_rejects();
	test_promote_many();
	test_fold_int();
	test_fold_keeps_traps();
	test_fold_float();
	test_identities();
	test_copy_propagate();
	test_single_copies();
	test_thread_constant();
	test_release_slots();
	test_cse();
	test_dead_code();
	test_verify_after_each_pass();
	test_side_effect_ops_kept();
	test_equivalence();
	test_inline();
	test_inline_support();
	test_pass_selection();
	test_general_regs();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_opt");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
