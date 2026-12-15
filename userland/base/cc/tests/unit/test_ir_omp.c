/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the IR additions for OpenMP: the operand positions of every
 * instruction, the deep copy of instructions, the region descriptions with
 * their verification rules, and their text form.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. ir_inst_operand_count and ir_inst_operand_at for every operation:
 *    three inline positions, and for a call the callee, each argument and
 *    the result address in that order (a table by hand from the instruction
 *    layout).
 * 2. ir_inst_copy of a call and of a switch: the copy and the original
 *    share no call description, argument array or case table; changing the
 *    copy leaves the original unchanged.
 * 3. The optimizer's results are unchanged after it uses the public operand
 *    functions: the existing IR tests and the -O1 output stay the same (the
 *    existing IR tests and the -O1 comparison cover it; no case here).
 * 4. A function made by ir_func_new has an empty omp_regions, freed with
 *    the module.
 * 5. Text round trip of region lines ("omp parallel r0 parent - blocks
 *    [b3,b10) slots [s4,s8) vregs [v20,v56) nthreads v3 if - flags 0"):
 *    printed and parsed back the same.
 * 6. Each verification rule broken once (a jump out of the range, a jump
 *    into the middle, a slot or register used outside, an outer register
 *    assigned inside, va_start inside, overlapping siblings, num_threads
 *    made inside, a region reaching the optimizer): one error each.
 * 7. A well-formed nest of regions: the verifier accepts it.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* The most arguments of a call in these tests. */
#define MAX_ARGS 3

/* What a child process does to reach an internal error. */
enum abort_case {
	ABORT_AT_PAST_CALL,
	ABORT_AT_PAST_ADD,
	ABORT_COPY_ONTO_ITSELF
};

/* Returns 1 when two operands are the same kind and value. */
static int
operand_equal(
	const struct ir_operand *left,
	const struct ir_operand *right)
{
	/* The kind decides which member of the union holds the value. */
	if (left->kind != right->kind)
		return 0;

	switch (left->kind) {
	case IR_OPD_VREG:
		return left->u.vreg == right->u.vreg;
	case IR_OPD_IMM:
		return left->u.imm == right->u.imm;
	case IR_OPD_GLOBAL:
		return left->u.global.symbol == right->u.global.symbol
		    && left->u.global.offset == right->u.global.offset;
	case IR_OPD_BLOCK:
		return left->u.block == right->u.block;
	default:
		break;
	}

	/* NONE has no value. */
	return 1;
}

/* Returns 1 when every field of two call descriptions (and their arguments) is equal. */
static int
call_equal(
	const struct ir_call *left,
	const struct ir_call *right)
{
	unsigned index;

	/* The fields of the description. */
	if (!operand_equal(&left->callee, &right->callee)
	    || left->arg_count != right->arg_count
	    || left->fixed_count != right->fixed_count
	    || left->variadic != right->variadic
	    || left->unprototyped != right->unprototyped
	    || left->ret_type != right->ret_type
	    || left->ret_ext != right->ret_ext
	    || left->ret_agg != right->ret_agg
	    || !operand_equal(&left->ret_address, &right->ret_address))
		return 0;

	/* Each argument. */
	for (index = 0; index < left->arg_count; index++) {
		if (!operand_equal(&left->args[index].value, &right->args[index].value)
		    || left->args[index].type != right->args[index].type
		    || left->args[index].ext != right->args[index].ext
		    || left->args[index].agg != right->args[index].agg)
			return 0;
	}

	/* Equal in every field. */
	return 1;
}

/* Returns 1 when the fields of two instructions other than the call and the switch table are equal. */
static int
inst_equal(
	const struct ir_inst *left,
	const struct ir_inst *right)
{
	unsigned index;

	/* The scalar fields. */
	if (left->op != right->op
	    || left->type != right->type
	    || left->from_type != right->from_type
	    || left->cond != right->cond
	    || left->result != right->result
	    || left->offset != right->offset
	    || left->slot != right->slot
	    || left->imm_low != right->imm_low
	    || left->imm_high != right->imm_high
	    || left->size != right->size
	    || left->align != right->align
	    || left->flags != right->flags
	    || left->agg != right->agg
	    || left->order != right->order
	    || left->failure_order != right->failure_order
	    || left->rmw_op != right->rmw_op
	    || left->loc.file != right->loc.file
	    || left->loc.line != right->loc.line
	    || left->loc.column != right->loc.column)
		return 0;

	/* The inline operands. */
	for (index = 0; index < 3; index++) {
		if (!operand_equal(&left->a[index], &right->a[index]))
			return 0;
	}

	/* Equal in every field. */
	return 1;
}

/* Runs one internal error in a child process; returns 1 when it ended by SIGABRT. */
static int
child_aborts(
	struct ir_module *module,
	enum abort_case which,
	struct ir_inst *call_inst,
	struct ir_inst *add_inst)
{
	pid_t child;
	pid_t waited;
	int status;
	int null_fd;

	/* The child's messages and core dump are not wanted. */
	fflush(NULL);
	child = fork();
	if (child < 0)
		return 0;
	if (child == 0) {
		check_child_no_core();
		null_fd = open("/dev/null", O_WRONLY);
		if (null_fd >= 0)
			dup2(null_fd, 2);

		switch (which) {
		case ABORT_AT_PAST_CALL:
			ir_inst_operand_at(call_inst, ir_inst_operand_count(call_inst));
			break;
		case ABORT_AT_PAST_ADD:
			ir_inst_operand_at(add_inst, 3);
			break;
		case ABORT_COPY_ONTO_ITSELF:
			ir_inst_copy(module, call_inst, call_inst);
			break;
		}

		/* Reaching here means no internal error was raised. */
		_exit(0);
	}

	/* Waits for the child. */
	waited = waitpid(child, &status, 0);
	if (waited != child)
		return 0;

	/* Only an abort counts. */
	return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}

/* Opens a module on x86_64 whose diagnostics go to a memory stream. */
static void
open_module(
	struct ir_module *module,
	struct zc_diag *diag,
	char **buffer,
	size_t *size,
	FILE **stream)
{
	/* A memory stream keeps the test away from the temporary directory. */
	*buffer = NULL;
	*size = 0;
	*stream = open_memstream(buffer, size);
	CHECK(*stream != NULL);
	zc_diag_init(diag, "test_ir_omp", *stream);
	ir_module_init(module, zc_target_find("x86_64"), diag);
}

/* Closes the module and its diagnostic stream. */
static void
close_module(
	struct ir_module *module,
	char **buffer,
	FILE *stream)
{
	/* The module first, then the stream and its buffer. */
	ir_module_free(module);
	fclose(stream);
	free(*buffer);
}

/* Checks the operand count and positions of every operation. */
static void
test_operand_positions(void)
{
	struct ir_module module;
	struct zc_diag diag;
	char *buffer;
	size_t size;
	FILE *stream;
	struct ir_inst inst;
	struct ir_inst add_inst;
	struct ir_call *call;
	unsigned counts[3];
	unsigned count_index;
	unsigned op;
	unsigned index;

	open_module(&module, &diag, &buffer, &size, &stream);

	/*
	 * Expected from the layout of struct ir_inst (ir/ir.h): an instruction
	 * with no call description has the three inline operands a[0] to a[2]
	 * and nothing else, whatever its operation.
	 */
	for (op = 0; op <= (unsigned)IR_UNREACHABLE; op++) {
		memset(&inst, 0, sizeof(inst));
		inst.op = (enum ir_op)op;
		CHECK_U64(ir_inst_operand_count(&inst), 3);
		for (index = 0; index < 3; index++)
			CHECK(ir_inst_operand_at(&inst, index) == &inst.a[index]);
	}

	/*
	 * Expected from the comment of ir_inst_operand_count (ir/ir.h): a call
	 * with no description has only the three inline positions.
	 */
	memset(&inst, 0, sizeof(inst));
	inst.op = IR_CALL;
	CHECK_U64(ir_inst_operand_count(&inst), 3);

	/*
	 * Expected from the comment of ir_inst_operand_count (ir/ir.h): only an
	 * IR_CALL has the extra positions, so another operation has 3 even when
	 * a call description is set.
	 */
	memset(&inst, 0, sizeof(inst));
	inst.op = IR_ADD;
	inst.call = ir_call_new(&module, 2);
	CHECK_U64(ir_inst_operand_count(&inst), 3);

	/*
	 * Expected from the comment of ir_inst_operand_count (ir/ir.h): a call
	 * with k arguments has 3 + 1 + k + 1 positions, in the order a[0] to
	 * a[2], callee, arguments 0 to k-1, result address.
	 */
	counts[0] = 0;
	counts[1] = 1;
	counts[2] = 3;
	for (count_index = 0; count_index < 3; count_index++) {
		memset(&inst, 0, sizeof(inst));
		inst.op = IR_CALL;
		call = ir_call_new(&module, counts[count_index]);
		inst.call = call;
		CHECK_U64(ir_inst_operand_count(&inst), 5 + counts[count_index]);
		for (index = 0; index < 3; index++)
			CHECK(ir_inst_operand_at(&inst, index) == &inst.a[index]);
		CHECK(ir_inst_operand_at(&inst, 3) == &call->callee);
		for (index = 0; index < counts[count_index]; index++)
			CHECK(ir_inst_operand_at(&inst, 4 + index) == &call->args[index].value);
		CHECK(ir_inst_operand_at(&inst, 4 + counts[count_index]) == &call->ret_address);
	}

	/*
	 * Expected from the comment of ir_inst_operand_at (ir/ir.h): an index
	 * out of range is an internal error.  A call with one argument has
	 * positions 0 to 5, so 6 is out of range; an add has positions 0 to 2,
	 * so 3 is out of range.
	 */
	memset(&inst, 0, sizeof(inst));
	inst.op = IR_CALL;
	inst.call = ir_call_new(&module, 1);
	memset(&add_inst, 0, sizeof(add_inst));
	add_inst.op = IR_ADD;
	CHECK(child_aborts(&module, ABORT_AT_PAST_CALL, &inst, &add_inst));
	CHECK(child_aborts(&module, ABORT_AT_PAST_ADD, &inst, &add_inst));

	close_module(&module, &buffer, stream);
}

/* Checks the deep copy of calls, switches and plain instructions. */
static void
test_inst_copy(void)
{
	struct ir_module module;
	struct zc_diag diag;
	char *buffer;
	size_t size;
	FILE *stream;
	struct ir_inst src;
	struct ir_inst dst;
	struct ir_call *call;
	struct ir_call *other;
	struct ir_switch *table;
	struct ir_agg agg_a;
	struct ir_agg agg_b;
	unsigned index;

	open_module(&module, &diag, &buffer, &size, &stream);
	memset(&agg_a, 0, sizeof(agg_a));
	memset(&agg_b, 0, sizeof(agg_b));

	/*
	 * Expected from the comment of ir_inst_copy (ir/ir.h): the copy of a
	 * call has its own description and its own argument array, and every
	 * field of both is equal to the original's.
	 */
	memset(&src, 0, sizeof(src));
	memset(&dst, 0, sizeof(dst));
	src.op = IR_CALL;
	src.type = IR_I32;
	src.result = 9;
	src.loc.file = "a.c";
	src.loc.line = 12;
	src.loc.column = 3;
	call = ir_call_new(&module, 3);
	src.call = call;
	call->callee = ir_opd_global(4, 8);
	call->args[0].value = ir_opd_vreg(11);
	call->args[0].type = IR_I8;
	call->args[0].ext = IR_EXT_SIGN;
	call->args[0].agg = NULL;
	call->args[1].value = ir_opd_imm(77);
	call->args[1].type = IR_I16;
	call->args[1].ext = IR_EXT_ZERO;
	call->args[1].agg = &agg_a;
	call->args[2].value = ir_opd_vreg(13);
	call->args[2].type = IR_BLK;
	call->args[2].ext = IR_EXT_NONE;
	call->args[2].agg = &agg_b;
	call->fixed_count = 2;
	call->variadic = 1;
	call->unprototyped = 1;
	call->ret_type = IR_BLK;
	call->ret_ext = IR_EXT_SIGN;
	call->ret_agg = &agg_b;
	call->ret_address = ir_opd_vreg(21);
	ir_inst_copy(&module, &dst, &src);
	CHECK(dst.call != src.call);
	CHECK(dst.call->args != src.call->args);
	CHECK(call_equal(dst.call, src.call));
	CHECK(inst_equal(&dst, &src));
	CHECK(dst.switch_table == NULL);

	/* The copy's argument array has room for every argument: a later allocation of the module does not disturb it. */
	other = ir_call_new(&module, MAX_ARGS);
	memset(other->args, 0xAA, MAX_ARGS * sizeof(*other->args));
	CHECK(call_equal(dst.call, src.call));

	/*
	 * Expected from the comment of ir_inst_operand_at (ir/ir.h): the
	 * pointer points into the call description, so a change through the
	 * copy's positions 3 and 4 changes only the copy's description.
	 */
	*ir_inst_operand_at(&dst, 4) = ir_opd_vreg(500);
	*ir_inst_operand_at(&dst, 3) = ir_opd_global(99, 0);
	CHECK_U64(src.call->args[0].value.kind, IR_OPD_VREG);
	CHECK_U64(src.call->args[0].value.u.vreg, 11);
	CHECK_U64(src.call->callee.kind, IR_OPD_GLOBAL);
	CHECK_U64(src.call->callee.u.global.symbol, 4);
	CHECK_U64(src.call->callee.u.global.offset, 8);
	CHECK_U64(dst.call->args[0].value.u.vreg, 500);
	CHECK_U64(dst.call->callee.u.global.symbol, 99);

	/*
	 * Expected from the comment of ir_inst_copy (ir/ir.h): a switch table
	 * is copied with its cases, so the copy shares nothing with the
	 * original and a change to the copy leaves the original alone.
	 */
	memset(&src, 0, sizeof(src));
	memset(&dst, 0, sizeof(dst));
	src.op = IR_SWITCH;
	table = ir_switch_new(&module, 3);
	src.switch_table = table;
	table->default_block = 7;
	for (index = 0; index < 3; index++) {
		table->cases[index].value = 10 + index;
		table->cases[index].block = 20 + index;
	}
	ir_inst_copy(&module, &dst, &src);
	CHECK(dst.switch_table != src.switch_table);
	CHECK(dst.switch_table->cases != src.switch_table->cases);
	CHECK_U64(dst.switch_table->case_count, 3);
	CHECK_U64(dst.switch_table->default_block, 7);
	for (index = 0; index < 3; index++) {
		CHECK_U64(dst.switch_table->cases[index].value, 10 + index);
		CHECK_U64(dst.switch_table->cases[index].block, 20 + index);
	}
	CHECK(dst.call == NULL);
	dst.switch_table->cases[1].block = 99;
	dst.switch_table->default_block = 98;
	CHECK_U64(src.switch_table->cases[1].block, 21);
	CHECK_U64(src.switch_table->default_block, 7);

	/*
	 * Expected from the comment of ir_inst_copy (ir/ir.h): a call with no
	 * arguments still gets a description of its own, with arg_count 0.
	 */
	memset(&src, 0, sizeof(src));
	memset(&dst, 0, sizeof(dst));
	src.op = IR_CALL;
	src.call = ir_call_new(&module, 0);
	src.call->callee = ir_opd_global(2, 0);
	ir_inst_copy(&module, &dst, &src);
	CHECK(dst.call != src.call);
	CHECK_U64(dst.call->arg_count, 0);
	CHECK(call_equal(dst.call, src.call));

	/*
	 * Expected from the comment of ir_inst_copy (ir/ir.h): every other
	 * field is copied as it is, and an instruction with no call or switch
	 * gets none.
	 */
	memset(&src, 0, sizeof(src));
	memset(&dst, 0, sizeof(dst));
	src.op = IR_LOAD;
	src.type = IR_I64;
	src.result = 5;
	src.a[0] = ir_opd_vreg(3);
	src.offset = -24;
	src.align = 8;
	src.flags = IR_FLAG_VOLATILE;
	src.order = IR_ORDER_ACQUIRE;
	src.loc.file = "b.c";
	src.loc.line = 40;
	src.loc.column = 7;
	ir_inst_copy(&module, &dst, &src);
	CHECK(inst_equal(&dst, &src));
	CHECK(dst.call == NULL);
	CHECK(dst.switch_table == NULL);

	/*
	 * Expected from the comment of ir_inst_copy (ir/ir.h): dst and src
	 * must not be the same instruction, which is an internal error.
	 */
	memset(&src, 0, sizeof(src));
	src.op = IR_CALL;
	src.call = ir_call_new(&module, 1);
	CHECK(child_aborts(&module, ABORT_COPY_ONTO_ITSELF, &src, &src));

	close_module(&module, &buffer, stream);
}

/* Checks that the OpenMP region list of a new function starts empty and is freed with the module. */
static void
test_region_list(void)
{
	struct ir_module module;
	struct zc_diag diag;
	char *buffer;
	size_t size;
	FILE *stream;
	struct ir_func *func;
	struct ir_omp_region *region;
	struct ir_omp_copy *copy;
	uint32_t symbol;

	open_module(&module, &diag, &buffer, &size, &stream);

	/*
	 * Expected from the comment of struct ir_func (ir/ir.h): ir_func_new
	 * makes omp_regions empty.
	 */
	symbol = ir_symbol_get(&module, "f", IR_SYM_FUNCTION);
	func = ir_func_new(&module, symbol, IR_VOID, NULL, 0);
	CHECK_U64(func->omp_regions.count, 0);

	/*
	 * Expected from the comment of struct ir_omp_region (ir/ir.h): ir_module_free
	 * frees the copies vector of each region and the region list; the
	 * address sanitizer would report a leak otherwise.
	 */
	region = zc_vec_push(&func->omp_regions);
	region->kind = IR_OMP_TASK;
	region->parent = IR_NONE;
	zc_vec_init(&region->copies, sizeof(struct ir_omp_copy));
	copy = zc_vec_push(&region->copies);
	copy->size = 4;
	copy = zc_vec_push(&region->copies);
	copy->size = 8;
	CHECK_U64(func->omp_regions.count, 1);
	CHECK_U64(region->copies.count, 2);

	close_module(&module, &buffer, stream);
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	test_operand_positions();
	test_inst_copy();
	test_region_list();

	/* Counts the cases that are not written yet. */
	CHECK_TODO();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_omp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
