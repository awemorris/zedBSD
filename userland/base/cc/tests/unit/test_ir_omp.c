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
 *    made inside, a region that is open or not sound): one error each.
 * 7. A well-formed nest of regions: the verifier accepts it.
 * 8. A module with a region stops the optimizer, the lowering and the code
 *    generator at their entry (an internal error).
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
#include "cg/cg.h"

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


/* The most bytes of a text or a diagnostic log in these tests. */
#define TEXT_MAX 8192

/* What reading and verifying one text did. */
struct run {
	int parse_status;
	int verify_status;
	unsigned long errors;
	char log[TEXT_MAX];
};

/* The module of the base form (a parallel region in the middle of four blocks), one line per element. */
static const char *const base_lines[] = {
	"func $main global () -> i32 {",
	"  slot s0 size 4 align 4 local",
	"  slot s1 size 4 align 4 local",
	"  omp parallel r0 parent - blocks [b1,b3) slots [s1,s2) vregs [v2,v4) nthreads v1 if - flags 0",
	"b0:",
	"  v1 = const.i32 4",
	"  br b1",
	"b1:",
	"  v2 = slotaddr s1",
	"  br b2",
	"b2:",
	"  v3 = const.i32 1",
	"  br b3",
	"b3:",
	"  ret 0",
	"}"
};

/* Two regions, the second inside the first, with nthreads 4, if v1 and proc_bind close. */
static const char *const nest_lines[] = {
	"func $main global () -> i32 {",
	"  slot s0 size 4 align 4 local",
	"  slot s1 size 4 align 4 local",
	"  slot s2 size 4 align 4 local",
	"  omp parallel r0 parent - blocks [b1,b6) slots [s1,s3) vregs [v2,v6) nthreads 4 if v1 flags 768",
	"  omp parallel r1 parent r0 blocks [b2,b5) slots [s2,s3) vregs [v3,v5) nthreads v1 if - flags 0",
	"b0:",
	"  v1 = const.i32 1",
	"  br b1",
	"b1:",
	"  v2 = slotaddr s1",
	"  br b2",
	"b2:",
	"  v3 = slotaddr s2",
	"  v4 = const.i32 2",
	"  br b3",
	"b3:",
	"  br b4",
	"b4:",
	"  br b5",
	"b5:",
	"  v5 = const.i32 3",
	"  br b6",
	"b6:",
	"  ret 0",
	"}"
};

/* A function with no region, in the printer's own form. */
static const char *const plain_lines[] = {
	"func $f global (i32 v1) -> i32 {",
	"  slot s0 size 4 align 4 local \"i\"",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i32 [v2+0], v1 align 4",
	"  v3 = load.i32 [v2+0] align 4",
	"  ret v3",
	"}"
};

/* Two siblings whose block extents (exit blocks included) meet at b2 and b3. */
static const char *const overlap_lines[] = {
	"func $main global () -> i32 {",
	"  omp parallel r0 parent - blocks [b1,b3) slots [s0,s0) vregs [v1,v1) nthreads - if - flags 0",
	"  omp parallel r1 parent - blocks [b2,b4) slots [s0,s0) vregs [v1,v1) nthreads - if - flags 0",
	"b0:",
	"  br b1",
	"b1:",
	"  br b2",
	"b2:",
	"  br b3",
	"b3:",
	"  br b4",
	"b4:",
	"  ret 0",
	"}"
};

/* Two siblings where the second begins at the first's exit block. */
static const char *const adjacent_lines[] = {
	"func $main global () -> i32 {",
	"  omp parallel r0 parent - blocks [b1,b3) slots [s0,s0) vregs [v1,v1) nthreads - if - flags 0",
	"  omp parallel r1 parent - blocks [b3,b5) slots [s0,s0) vregs [v1,v1) nthreads - if - flags 0",
	"b0:",
	"  br b1",
	"b1:",
	"  br b2",
	"b2:",
	"  br b3",
	"b3:",
	"  br b4",
	"b4:",
	"  br b5",
	"b5:",
	"  ret 0",
	"}"
};

/* Two siblings with the exit block of the first between them. */
static const char *const sibling_lines[] = {
	"func $main global () -> i32 {",
	"  omp parallel r0 parent - blocks [b1,b3) slots [s0,s0) vregs [v1,v1) nthreads - if - flags 0",
	"  omp parallel r1 parent - blocks [b4,b6) slots [s0,s0) vregs [v1,v1) nthreads - if - flags 0",
	"b0:",
	"  br b1",
	"b1:",
	"  br b2",
	"b2:",
	"  br b3",
	"b3:",
	"  br b4",
	"b4:",
	"  br b5",
	"b5:",
	"  br b6",
	"b6:",
	"  ret 0",
	"}"
};

/* Three regions, each inside the one before. */
static const char *const deep_lines[] = {
	"func $main global () -> i32 {",
	"  omp parallel r0 parent - blocks [b1,b6) slots [s0,s0) vregs [v1,v1) nthreads - if - flags 0",
	"  omp parallel r1 parent r0 blocks [b2,b5) slots [s0,s0) vregs [v1,v1) nthreads - if - flags 0",
	"  omp parallel r2 parent r1 blocks [b3,b4) slots [s0,s0) vregs [v1,v1) nthreads - if - flags 0",
	"b0:",
	"  br b1",
	"b1:",
	"  br b2",
	"b2:",
	"  br b3",
	"b3:",
	"  br b4",
	"b4:",
	"  br b5",
	"b5:",
	"  br b6",
	"b6:",
	"  ret 0",
	"}"
};

/* A parameter register inside the range. */
static const char *const param_register_lines[] = {
	"func $f global (i32 v1) -> i32 {",
	"  omp parallel r0 parent - blocks [b1,b2) slots [s0,s0) vregs [v1,v3) nthreads - if - flags 0",
	"b0:",
	"  br b1",
	"b1:",
	"  v2 = const.i32 1",
	"  br b2",
	"b2:",
	"  ret 0",
	"}"
};

/* An aggregate parameter whose slot is inside the range. */
static const char *const param_slot_lines[] = {
	"agg A0 size 8 align 8 leaves 0:i64",
	"func $f global (blk A0 s0) -> void {",
	"  slot s0 size 8 align 8 taken",
	"  omp parallel r0 parent - blocks [b1,b2) slots [s0,s1) vregs [v1,v1) nthreads - if - flags 0",
	"b0:",
	"  br b1",
	"b1:",
	"  br b2",
	"b2:",
	"  ret",
	"}"
};

/* Joins the lines of a text, each followed by a newline, into text. */
static void
join_lines(
	char *text,
	const char *const *lines,
	size_t count)
{
	size_t index;

	/* Each line and its newline; the buffer is large enough for these fixed texts. */
	text[0] = '\0';
	for (index = 0; index < count; index++) {
		strcat(text, lines[index]);
		strcat(text, "\n");
	}
}

/* Counts the places a needle occurs in a text. */
static unsigned
count_text(
	const char *text,
	const char *needle)
{
	unsigned count;
	const char *found;

	/* Walks from one occurrence to the next. */
	count = 0;
	found = strstr(text, needle);
	while (found != NULL) {
		count++;
		found = strstr(found + 1, needle);
	}

	return count;
}

/* Writes into to a copy of from_text in which the one place of old is replaced with new_text; the place must be unique. */
static void
edit_text(
	char *to,
	const char *from_text,
	const char *old,
	const char *new_text)
{
	const char *found;
	size_t head;

	/* The old text must be there exactly once, or the test would not change what it says it changes. */
	found = strstr(from_text, old);
	CHECK(found != NULL);
	CHECK_U64(count_text(from_text, old), 1);
	if (found == NULL) {
		strcpy(to, from_text);
		return;
	}

	head = (size_t)(found - from_text);
	memcpy(to, from_text, head);
	strcpy(to + head, new_text);
	strcat(to, found + strlen(old));
}

/* Reads and verifies text in a fresh module; keeps the statuses and the log. */
static void
run_text(
	const char *text,
	struct run *result)
{
	struct ir_module module;
	struct zc_diag diag;
	char *buffer;
	size_t size;
	FILE *stream;

	open_module(&module, &diag, &buffer, &size, &stream);
	result->verify_status = 0;
	result->parse_status = ir_parse(text, strlen(text), "omp.ir", &module);
	if (result->parse_status == 0)
		result->verify_status = ir_verify(&module, &diag);

	/* The log is read after the stream is flushed. */
	fflush(stream);
	if (size >= sizeof(result->log))
		size = sizeof(result->log) - 1;

	memcpy(result->log, buffer, size);
	result->log[size] = '\0';
	result->errors = diag.error_count;
	close_module(&module, &buffer, stream);
}

/* Shows the log of a case that failed. */
static void
show_log(
	const char *name,
	const struct run *result,
	unsigned long failures_before)
{
	/* Only a case that failed prints. */
	if (check_failures != failures_before)
		printf("case %s: parse %d verify %d errors %lu\n%s", name, result->parse_status, result->verify_status, result->errors, result->log);
}

/* Checks that a text reads and passes every rule. */
static void
expect_clean(
	const char *name,
	const char *text)
{
	struct run result;
	unsigned long before;

	before = check_failures;
	run_text(text, &result);
	CHECK_I64(result.parse_status, 0);
	CHECK_I64(result.verify_status, 0);
	CHECK_U64(result.errors, 0);
	show_log(name, &result, before);
}

/* Checks that a text reads and that the verifier reports one error, of the given rule, with the given words in it. */
static void
expect_rule(
	const char *name,
	const char *text,
	const char *rule,
	const char *words)
{
	struct run result;
	char marker[32];
	unsigned long before;

	before = check_failures;
	run_text(text, &result);
	sprintf(marker, "IR verify %s:", rule);
	CHECK_I64(result.parse_status, 0);
	CHECK_I64(result.verify_status, -1);
	CHECK_U64(result.errors, 1);
	CHECK_U64(count_text(result.log, marker), 1);
	CHECK(strstr(result.log, words) != NULL);
	show_log(name, &result, before);
}

/* Checks that a text reads and that the log holds the given number of lines of one rule and the given number of errors in all. */
static void
expect_count(
	const char *name,
	const char *text,
	const char *rule,
	unsigned count,
	unsigned long errors)
{
	struct run result;
	char marker[32];
	unsigned long before;

	before = check_failures;
	run_text(text, &result);
	sprintf(marker, "IR verify %s:", rule);
	CHECK_I64(result.parse_status, 0);
	CHECK_U64(count_text(result.log, marker), count);
	CHECK_U64(result.errors, errors);
	show_log(name, &result, before);
}

/* Checks that a text is printed back as it is after it is read (and that it passes every rule). */
static void
expect_roundtrip(
	const char *name,
	const char *text)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf printed;
	char *buffer;
	size_t size;
	FILE *stream;
	unsigned long before;

	before = check_failures;
	open_module(&module, &diag, &buffer, &size, &stream);
	CHECK_I64(ir_parse(text, strlen(text), "omp.ir", &module), 0);
	CHECK_I64(ir_verify(&module, &diag), 0);
	zc_buf_init(&printed);
	ir_print(&module, &printed);
	zc_buf_putc(&printed, 0);
	CHECK_STR((const char *)printed.data, text);
	zc_buf_free(&printed);
	fflush(stream);
	if (check_failures != before)
		printf("case %s\n%s", name, buffer);

	close_module(&module, &buffer, stream);
}

/* Checks that a text is printed back as it is after it is read, without the rules being checked (a region that is open or has a flag the rules refuse still has a text form). */
static void
expect_print_same(
	const char *name,
	const char *text)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf printed;
	char *buffer;
	size_t size;
	FILE *stream;
	unsigned long before;

	before = check_failures;
	open_module(&module, &diag, &buffer, &size, &stream);
	CHECK_I64(ir_parse(text, strlen(text), "omp.ir", &module), 0);
	zc_buf_init(&printed);
	ir_print(&module, &printed);
	zc_buf_putc(&printed, 0);
	CHECK_STR((const char *)printed.data, text);
	zc_buf_free(&printed);
	fflush(stream);
	if (check_failures != before)
		printf("case %s\n%s", name, buffer);

	close_module(&module, &buffer, stream);
}

/* Checks that a text does not read: status -1, one error, with the given words in it. */
static void
expect_parse_error(
	const char *name,
	const char *text,
	const char *words)
{
	struct run result;
	unsigned long before;

	before = check_failures;
	run_text(text, &result);
	CHECK_I64(result.parse_status, -1);
	CHECK_U64(result.errors, 1);
	CHECK(strstr(result.log, words) != NULL);
	show_log(name, &result, before);
}

/*
 * Makes the base form with the API instead of the text: a function with two
 * slots, four blocks and one parallel region of blocks [b1,b3), slots
 * [s1,s2) and the registers made in b1 and b2.  A variant changes one
 * thing: 1 makes num_threads an i64 register made outside, 2 ends b2 with a
 * switch that has no table.
 */
static struct ir_func *
build_api_function(
	struct ir_module *module,
	int variant)
{
	struct ir_func *func;
	struct ir_block *block[4];
	struct ir_builder builder;
	struct ir_omp_region *region;
	struct ir_inst *terminator;
	uint32_t symbol;
	ir_vreg wide;
	ir_vreg count;
	ir_vreg begin;
	unsigned index;

	symbol = ir_symbol_get(module, "main", IR_SYM_FUNCTION);
	func = ir_func_new(module, symbol, IR_I32, NULL, 0);
	ir_slot_new(func, 4, 4, NULL);
	ir_slot_new(func, 4, 4, NULL);
	for (index = 0; index < 4; index++)
		block[index] = ir_block_new(func);

	/* The entry makes the values the region's clauses use. */
	ir_builder_init(&builder, module, func);
	ir_builder_set_block(&builder, block[0]);
	wide = 0;
	if (variant == 1)
		wide = ir_emit_const(&builder, IR_I64, 7, 0);

	count = ir_emit_const(&builder, IR_I32, 4, 0);
	ir_emit_br(&builder, block[1]);

	/* The region's registers are the ones made from here to the end of b2. */
	begin = func->vreg_count + 1;
	ir_builder_set_block(&builder, block[1]);
	ir_emit_slotaddr(&builder, 1);
	ir_emit_br(&builder, block[2]);
	ir_builder_set_block(&builder, block[2]);
	ir_emit_const(&builder, IR_I32, 1, 0);
	ir_emit_br(&builder, block[3]);
	ir_builder_set_block(&builder, block[3]);
	ir_emit_ret(&builder, ir_opd_imm(0));

	/* The description, as om_region_begin and om_region_end leave it. */
	region = zc_vec_push(&func->omp_regions);
	memset(region, 0, sizeof(*region));
	region->kind = IR_OMP_PARALLEL;
	region->parent = IR_NONE;
	region->block_begin = 1;
	region->block_end = 3;
	region->slot_begin = 1;
	region->slot_end = 2;
	region->vreg_begin = begin;
	region->vreg_end = func->vreg_count + 1;
	region->num_threads = ir_opd_vreg(variant == 1 ? wide : count);
	zc_vec_init(&region->copies, sizeof(struct ir_omp_copy));

	/* Variant 2: b2 ends in a switch whose table was never made. */
	if (variant == 2) {
		terminator = ir_inst_at(block[2], 1);
		terminator->op = IR_SWITCH;
		terminator->type = IR_I32;
		terminator->a[0] = ir_opd_vreg(count);
		terminator->a[1] = ir_opd_none();
		terminator->switch_table = NULL;
	}

	return func;
}

/* Runs one entry point of the later passes on a module in a child process; returns 1 when it ended by SIGABRT. */
static int
entry_aborts(
	struct ir_module *module,
	int which)
{
	pid_t child;
	pid_t waited;
	int status;
	int null_fd;
	struct zc_buf out;
	struct zc_diag diag;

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

		zc_buf_init(&out);
		zc_diag_init(&diag, "test_ir_omp", NULL);
		switch (which) {
		case 0:
			ir_opt_run(module, 1);
			break;
		case 1:
			ir_opt_run(module, 0);
			break;
		case 2:
			ir_lower_run(module);
			break;
		case 3:
			cg_compile(module, 0, &out, &diag);
			break;
		default:
			ir_print(module, &out);
			break;
		}

		/* Reaching here means no internal error was raised. */
		_exit(0);
	}

	/* Waits for the child; only an abort counts. */
	waited = waitpid(child, &status, 0);
	if (waited != child)
		return 0;

	return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}

/* Reads a text, prints it, reads the print and prints again: the two prints are the same and the second passes the rules. */
static void
test_text_roundtrip(void)
{
	struct ir_module module;
	struct ir_module again;
	struct zc_diag diag;
	struct zc_diag again_diag;
	struct zc_buf first;
	struct zc_buf second;
	char *buffer;
	char *again_buffer;
	size_t size;
	size_t again_size;
	FILE *stream;
	FILE *again_stream;
	char text[TEXT_MAX];

	/*
	 * Expected from the text form of the base form: a parallel region prints
	 * as the line the reader accepts, after the slots and before the blocks.
	 */
	join_lines(text, base_lines, sizeof(base_lines) / sizeof(base_lines[0]));
	expect_roundtrip("5a", text);

	/* Two nested regions with an immediate thread count, a register condition and proc_bind close (3 << 8 = 768). */
	join_lines(text, nest_lines, sizeof(nest_lines) / sizeof(nest_lines[0]));
	expect_roundtrip("5b", text);

	/* A function made with the API prints, reads back and prints the same. */
	open_module(&module, &diag, &buffer, &size, &stream);
	build_api_function(&module, 0);
	CHECK_I64(ir_verify(&module, &diag), 0);
	zc_buf_init(&first);
	ir_print(&module, &first);
	zc_buf_putc(&first, 0);
	CHECK(strstr((const char *)first.data, "\n  omp parallel r0 parent - blocks [b1,b3) slots [s1,s2) vregs [v2,v4) nthreads v1 if - flags 0\nb0:\n") != NULL);
	open_module(&again, &again_diag, &again_buffer, &again_size, &again_stream);
	CHECK_I64(ir_parse((const char *)first.data, first.length - 1, "api.ir", &again), 0);
	CHECK_I64(ir_verify(&again, &again_diag), 0);
	zc_buf_init(&second);
	ir_print(&again, &second);
	zc_buf_putc(&second, 0);
	CHECK_STR((const char *)second.data, (const char *)first.data);
	zc_buf_free(&first);
	zc_buf_free(&second);
	close_module(&again, &again_buffer, again_stream);
	close_module(&module, &buffer, stream);

	/* A function with no region prints no region line. */
	join_lines(text, plain_lines, sizeof(plain_lines) / sizeof(plain_lines[0]));
	expect_roundtrip("5d", text);
	CHECK(strstr(text, "omp") == NULL);
}

/* Reads wrong region lines: each is one reading error with its words. */
static void
test_text_errors(void)
{
	char base[TEXT_MAX];
	char text[TEXT_MAX];

	join_lines(base, base_lines, sizeof(base_lines) / sizeof(base_lines[0]));

	/* A region line comes before the first block label. */
	edit_text(text, base, "  omp parallel r0 parent - blocks [b1,b3) slots [s1,s2) vregs [v2,v4) nthreads v1 if - flags 0\nb0:\n", "b0:\n  omp parallel r0 parent - blocks [b1,b3) slots [s1,s2) vregs [v2,v4) nthreads v1 if - flags 0\n");
	expect_parse_error("5e label", text, "omp region line after a block label");

	/* Regions are numbered from 0 in order. */
	edit_text(text, base, "omp parallel r0", "omp parallel r1");
	expect_parse_error("5e number", text, "region number out of order");

	/* A parent is an earlier region. */
	edit_text(text, base, "r0 parent -", "r0 parent r0");
	expect_parse_error("5e parent", text, "parent region must come before");

	/* Only a parallel region has a text form. */
	edit_text(text, base, "omp parallel", "omp task");
	expect_parse_error("5e kind", text, "expected parallel");

	/* A number above what a block or register can have is refused by the number reader. */
	edit_text(text, base, "blocks [b1,b3)", "blocks [b4294967295,b3)");
	expect_parse_error("5e range", text, "number out of range");

	/* The flags are an unsigned int. */
	edit_text(text, base, "flags 0", "flags 4294967296");
	expect_parse_error("5e flags", text, "flags out of range");

	/* A second region line with the number 0 is out of order too (the next number is 1). */
	edit_text(text, base, "  omp parallel r0 parent - blocks [b1,b3) slots [s1,s2) vregs [v2,v4) nthreads v1 if - flags 0\n", "  omp parallel r0 parent - blocks [b1,b3) slots [s1,s2) vregs [v2,v4) nthreads v1 if - flags 0\n  omp parallel r0 parent - blocks [b1,b3) slots [s1,s2) vregs [v2,v4) nthreads v1 if - flags 0\n");
	expect_parse_error("5e twice", text, "region number out of order");

	/* The largest flags value reads and prints back; a region that is open has a text form too; an immediate may be negative. */
	edit_text(text, base, "flags 0", "flags 4294967295");
	expect_print_same("5f flags", text);
	edit_text(text, base, "blocks [b1,b3)", "blocks [b1,-)");
	expect_print_same("5f open", text);
	edit_text(text, base, "nthreads v1 if -", "nthreads -1 if -");
	expect_print_same("5f negative", text);

	/* The reader makes the registers between the last one named and the end of the range, up to a gap of 4096 and not more. */
	edit_text(text, base, "vregs [v2,v4)", "vregs [v2,v4100)");
	expect_clean("6n gap", text);
	edit_text(text, base, "vregs [v2,v4)", "vregs [v2,v4101)");
	expect_parse_error("6n too far", text, "register number is too large");
}

/* Breaks each rule of one region once, by changing one place of the base form. */
static void
test_region_rules(void)
{
	char base[TEXT_MAX];
	char text[TEXT_MAX];
	char more[TEXT_MAX];

	join_lines(base, base_lines, sizeof(base_lines) / sizeof(base_lines[0]));

	/*
	 * Expected from rules 1 to 11 in ir/ir.h: the base form keeps all of
	 * them (the exit block b3 exists, the register end is vreg_count + 1).
	 */
	expect_clean("7 base", base);

	/* Rule 1: b1 is inside [b1,b3) and jumps to b0, which is outside and is not the exit block. */
	edit_text(text, base, "  v2 = slotaddr s1\n  br b2\n", "  v2 = slotaddr s1\n  br b0\n");
	expect_rule("6a", text, "O1", "block b1 jumps out of the region to b0");

	/* Rule 2: b0 is outside and jumps into the middle of the range, to b2. */
	edit_text(text, base, "  v1 = const.i32 4\n  br b1\n", "  v1 = const.i32 4\n  br b2\n");
	expect_rule("6b", text, "O2", "block b0 jumps into the middle of the region at b2");

	/* Rule 3: the exit block b3 is outside and uses the region's slot s1. */
	edit_text(text, base, "  br b3\nb3:\n  ret 0\n", "  br b3\nb3:\n  v4 = slotaddr s1\n  ret 0\n");
	expect_rule("6c", text, "O3", "slot s1 is used outside the region");

	/* Rule 3: the exit block reads the register v3 that the region made. */
	edit_text(text, base, "  br b3\nb3:\n  ret 0\n", "  br b3\nb3:\n  v4 = add.i32 v3, 1\n  ret 0\n");
	expect_rule("6d", text, "O3", "register v3 is used outside the region");

	/* Rule 4: v1 was made in b0, outside, and b2 assigns it. */
	edit_text(text, base, "  v3 = const.i32 1\n  br b3\n", "  v3 = const.i32 1\n  v1 = const.i32 2\n  br b3\n");
	expect_rule("6e", text, "O4", "register v1 made outside the region is assigned inside it");

	/* Rule 5: the function takes a variable number of arguments and b2 starts the list (in a slot whose address is taken, as a list must be). */
	edit_text(text, base, "func $main global () -> i32 {", "func $main global (...) -> i32 {");
	edit_text(more, text, "  v3 = const.i32 1\n  br b3\n", "  vastart [v2]\n  v3 = const.i32 1\n  br b3\n");
	edit_text(text, more, "slot s1 size 4 align 4 local", "slot s1 size 4 align 4 taken");
	expect_rule("6f", text, "O5", "va_start inside the region");

	/* Rule 7: the thread count is a register that the region itself makes. */
	edit_text(text, base, "nthreads v1 if", "nthreads v3 if");
	expect_rule("6i", text, "O7", "num_threads is made inside the region");

	/* Rule 7: an if value is 0 or 1 when it is an immediate. */
	edit_text(text, base, "if - flags", "if 2 flags");
	expect_rule("6j", text, "O7", "if_value is not 0 or 1");

	/* Rule 9: b2 returns from inside the range (and does not jump, so rule 1 is quiet). */
	edit_text(text, base, "  v3 = const.i32 1\n  br b3\n", "  v3 = const.i32 1\n  ret 0\n");
	expect_rule("6k", text, "O9", "return inside the region");

	/* Rule 10: the block end is not set. */
	edit_text(text, base, "blocks [b1,b3)", "blocks [b1,-)");
	expect_rule("6l", text, "O10", "region r0 is not closed");

	/* Rule 11: the exit block must exist (the function has 4 blocks), the slot end is at most the slot count (2). */
	edit_text(text, base, "blocks [b1,b3)", "blocks [b1,b4)");
	expect_rule("6m block", text, "O11", "the block range is not sound");
	edit_text(text, base, "slots [s1,s2)", "slots [s1,s3)");
	expect_rule("6m slot", text, "O11", "the slot range is not sound");

	/* Rule 11: registers are 1 to 3, and the begin is at most the end. */
	edit_text(text, base, "vregs [v2,v4)", "vregs [v0,v4)");
	expect_rule("6m vreg0", text, "O11", "the register range is not sound");
	edit_text(text, base, "vregs [v2,v4)", "vregs [v3,v2)");
	expect_rule("6m vreg order", text, "O11", "the register range is not sound");

	/* Rule 11: the low byte of the flags belongs to the runtime's fork flags. */
	edit_text(text, base, "if - flags 0", "if - flags 1");
	expect_rule("6m flags", text, "O11", "flags 0x1 use the low byte");

	/* The end of the registers may be above every register an instruction names: the reader makes v4 (the end is vreg_count + 1 = 5). */
	edit_text(text, base, "vregs [v2,v4)", "vregs [v2,v5)");
	expect_clean("6n", text);
	expect_roundtrip("6n round trip", text);

	/* Rule 11 and 10: an empty block range, and each end that is not set. */
	edit_text(text, base, "blocks [b1,b3)", "blocks [b1,b1)");
	expect_rule("6m empty", text, "O11", "the block range is not sound");
	edit_text(text, base, "slots [s1,s2)", "slots [s1,-)");
	expect_rule("6l slot", text, "O10", "region r0 is not closed");
	edit_text(text, base, "vregs [v2,v4)", "vregs [v2,-)");
	expect_rule("6l vreg", text, "O10", "region r0 is not closed");

	/* A jump from outside to the exit block is not a jump into the range; neither is an immediate if value of 0 or 1. */
	edit_text(text, base, "  v1 = const.i32 4\n  br b1\n", "  v1 = const.i32 4\n  br b3\n");
	expect_clean("7d", text);
	edit_text(text, base, "if - flags", "if 1 flags");
	expect_clean("7e", text);
	edit_text(text, base, "if - flags", "if 0 flags");
	expect_clean("7f", text);

	/* Rule 1 through a conditional branch, either way round, and through a switch (cases, then the default). */
	edit_text(text, base, "  v2 = slotaddr s1\n  br b2\n", "  v2 = slotaddr s1\n  cbr v1, b2, b0\n");
	expect_rule("6a cbr false", text, "O1", "block b1 jumps out of the region to b0");
	edit_text(text, base, "  v2 = slotaddr s1\n  br b2\n", "  v2 = slotaddr s1\n  cbr v1, b0, b2\n");
	expect_rule("6a cbr true", text, "O1", "block b1 jumps out of the region to b0");
	edit_text(text, base, "  v3 = const.i32 1\n  br b3\n", "  v3 = const.i32 1\n  switch.i32 v1 [1: b0] default b3\n");
	expect_rule("6a switch case", text, "O1", "block b2 jumps out of the region to b0");
	edit_text(text, base, "  v3 = const.i32 1\n  br b3\n", "  v3 = const.i32 1\n  switch.i32 v1 [1: b3] default b0\n");
	expect_rule("6a switch default", text, "O1", "block b2 jumps out of the region to b0");
	edit_text(text, base, "  v3 = const.i32 1\n  br b3\n", "  v3 = const.i32 1\n  switch.i32 v1 [1: b3, 2: b0] default b3\n");
	expect_rule("6a switch second case", text, "O1", "block b2 jumps out of the region to b0");
	edit_text(text, base, "  v3 = const.i32 1\n  br b3\n", "  v3 = const.i32 1\n  switch.i32 v1 [1: b3, 2: b2] default b3\n");
	expect_clean("7g", text);

	/* Rule 2 through a conditional branch and a switch from outside; the exit block is outside the range too. */
	edit_text(text, base, "  v1 = const.i32 4\n  br b1\n", "  v1 = const.i32 4\n  cbr v1, b1, b2\n");
	expect_rule("6b cbr", text, "O2", "block b0 jumps into the middle of the region at b2");
	edit_text(text, base, "  v1 = const.i32 4\n  br b1\n", "  v1 = const.i32 4\n  switch.i32 v1 [1: b1] default b2\n");
	expect_rule("6b switch default", text, "O2", "block b0 jumps into the middle of the region at b2");
	edit_text(text, base, "  v1 = const.i32 4\n  br b1\n", "  v1 = const.i32 4\n  switch.i32 v1 [1: b2] default b1\n");
	expect_rule("6b switch case", text, "O2", "block b0 jumps into the middle of the region at b2");
	edit_text(text, base, "b3:\n  ret 0\n", "b3:\n  br b2\n");
	expect_rule("6b exit", text, "O2", "block b3 jumps into the middle of the region at b2");

	/* Rule 3: the block before the range uses the slot; a call outside takes a register of the range as an argument. */
	edit_text(text, base, "  v1 = const.i32 4\n  br b1\n", "  v1 = const.i32 4\n  v4 = slotaddr s1\n  br b1\n");
	expect_rule("6c before", text, "O3", "slot s1 is used outside the region");
	edit_text(text, base, "  v1 = const.i32 4\n  br b1\n", "  v1 = const.i32 4\n  v4 = add.i32 v3, 1\n  br b1\n");
	expect_rule("6d before", text, "O3", "register v3 is used outside the region");
	edit_text(text, base, "  br b3\nb3:\n  ret 0\n", "  br b3\nb3:\n  v3 = const.i32 2\n  ret 0\n");
	expect_rule("6d result", text, "O3", "register v3 is used outside the region");
	edit_text(more, base, "func $main", "declare func $g\nfunc $main");
	edit_text(text, more, "  br b3\nb3:\n  ret 0\n", "  br b3\nb3:\n  call.void $g(i32 v3)\n  ret 0\n");
	expect_rule("6d call argument", text, "O3", "register v3 is used outside the region");
	edit_text(text, more, "  br b3\nb3:\n  ret 0\n", "  br b3\nb3:\n  call.void $g(i32 v1)\n  ret 0\n");
	expect_clean("7h", text);


	/* A jump from inside back to the first block is inside the range. */
	edit_text(text, base, "  v3 = const.i32 1\n  br b3\n", "  v3 = const.i32 1\n  cbr v1, b1, b3\n");
	expect_clean("7i", text);

	/* The register that comes after the range (the next one made) is outside it. */
	edit_text(more, base, "b3:\n  ret 0\n", "b3:\n  v4 = const.i32 1\n  ret 0\n");
	edit_text(text, more, "nthreads v1 if", "nthreads v4 if");
	expect_clean("7j", text);

	/* Each rule's sentence is said once for a region, however many instructions break it: slot and register are two sentences. */
	edit_text(text, base, "  br b3\nb3:\n  ret 0\n", "  br b3\nb3:\n  v4 = slotaddr s1\n  v5 = slotaddr s1\n  v6 = add.i32 v3, 1\n  v7 = add.i32 v3, v3\n  ret 0\n");
	expect_count("dup O3", text, "O3", 2, 2);
	edit_text(text, base, "  v3 = const.i32 1\n  br b3\n", "  v3 = const.i32 1\n  v1 = const.i32 2\n  v1 = const.i32 3\n  br b3\n");
	expect_count("dup O4", text, "O4", 1, 1);
	edit_text(text, base, "  v2 = slotaddr s1\n  br b2\n", "  v2 = slotaddr s1\n  ret 0\n");
	edit_text(more, text, "  v3 = const.i32 1\n  br b3\n", "  v3 = const.i32 1\n  ret 0\n");
	expect_count("dup O9", more, "O9", 1, 1);
	edit_text(text, base, "  v2 = slotaddr s1\n  br b2\n", "  v2 = slotaddr s1\n  cbr v1, b0, b0\n");
	edit_text(more, text, "  v3 = const.i32 1\n  br b3\n", "  v3 = const.i32 1\n  br b0\n");
	expect_count("dup O1", more, "O1", 1, 1);
	edit_text(text, base, "  v1 = const.i32 4\n  br b1\n", "  v1 = const.i32 4\n  cbr v1, b2, b2\n");
	expect_count("dup O2", text, "O2", 1, 1);
	edit_text(text, base, "nthreads v1 if - flags", "nthreads v3 if 2 flags");
	expect_count("two O7", text, "O7", 2, 2);

	/* Rule 4: the register after the range is outside it, so assigning it inside is wrong. */
	edit_text(more, base, "b3:\n  ret 0\n", "b3:\n  v4 = const.i32 1\n  ret 0\n");
	edit_text(text, more, "  v3 = const.i32 1\n  br b3\n", "  v3 = const.i32 1\n  v4 = const.i32 2\n  br b3\n");
	expect_rule("6e end", text, "O4", "register v4 made outside the region is assigned inside it");

	/* Rule 3: the slot and the register after the ranges are outside them, so the exit block may use them. */
	edit_text(more, base, "  slot s1 size 4 align 4 local\n", "  slot s1 size 4 align 4 local\n  slot s2 size 4 align 4 taken\n");
	edit_text(text, more, "b3:\n  ret 0\n", "b3:\n  v4 = slotaddr s2\n  v5 = add.i64 v4, 1\n  ret 0\n");
	expect_clean("7l", text);

	/* Rule 11: the whole low byte of the flags is the runtime's, not only its low bits. */
	edit_text(text, base, "if - flags 0", "if - flags 128");
	expect_rule("6m flags high", text, "O11", "flags 0x80 use the low byte");

	/* The reader makes the registers up to the end of the range less one, and no more. */
	{
		struct ir_module module;
		struct zc_diag diag;
		char *buffer;
		size_t size;
		FILE *stream;
		const struct ir_symbol *symbol;

		edit_text(text, base, "vregs [v2,v4)", "vregs [v2,v5)");
		open_module(&module, &diag, &buffer, &size, &stream);
		CHECK_I64(ir_parse(text, strlen(text), "omp.ir", &module), 0);
		symbol = ir_symbol_at(&module, ir_symbol_get(&module, "main", IR_SYM_FUNCTION));
		CHECK(symbol->func != NULL);
		if (symbol->func != NULL) {
			CHECK_U64(symbol->func->vreg_count, 4);
			CHECK_U64(((const struct ir_omp_region *)zc_vec_at(&symbol->func->omp_regions, 0))->vreg_end, 5);
		}

		close_module(&module, &buffer, stream);
	}

	/* A function with va_start twice inside has one sentence. */
	edit_text(text, base, "func $main global () -> i32 {", "func $main global (...) -> i32 {");
	edit_text(more, text, "slot s1 size 4 align 4 local", "slot s1 size 4 align 4 taken");
	edit_text(text, more, "  v3 = const.i32 1\n  br b3\n", "  vastart [v2]\n  vastart [v2]\n  v3 = const.i32 1\n  br b3\n");
	expect_count("dup O5", text, "O5", 1, 1);
}

/* Parameters inside the range, nesting and siblings. */
static void
test_region_nesting(void)
{
	char text[TEXT_MAX];
	char more[TEXT_MAX];
	char nest[TEXT_MAX];
	char sibling[TEXT_MAX];
	char deep[TEXT_MAX];

	/* Rule 3: a register parameter is made at the entry, so it is never inside the range. */
	join_lines(text, param_register_lines, sizeof(param_register_lines) / sizeof(param_register_lines[0]));
	expect_rule("6o", text, "O3", "register v1 is used outside the region");

	/* Rule 3: so is the slot of an aggregate parameter. */
	join_lines(text, param_slot_lines, sizeof(param_slot_lines) / sizeof(param_slot_lines[0]));
	expect_rule("6p", text, "O3", "slot s0 is used outside the region");

	/* Rule 3: a second aggregate parameter's slot inside the range is the same sentence. */
	edit_text(more, text, "func $f global (blk A0 s0) -> void {", "func $f global (blk A0 s0, blk A0 s1) -> void {");
	edit_text(text, more, "  slot s0 size 8 align 8 taken\n", "  slot s0 size 8 align 8 taken\n  slot s1 size 8 align 8 taken\n");
	edit_text(more, text, "slots [s0,s1)", "slots [s0,s2)");
	expect_rule("6p two", more, "O3", "slot s0 is used outside the region");

	/* Rule 3: a parameter register just after the range is outside it. */
	join_lines(text, param_register_lines, sizeof(param_register_lines) / sizeof(param_register_lines[0]));
	edit_text(more, text, "func $f global (i32 v1) -> i32 {", "func $f global (i32 v2) -> i32 {");
	edit_text(text, more, "vregs [v1,v3)", "vregs [v1,v2)");
	edit_text(more, text, "  v2 = const.i32 1\n", "  v1 = const.i32 1\n");
	expect_clean("7m", more);

	/* Rule 6: extents [b1,b3] and [b2,b4] cross. */
	join_lines(text, overlap_lines, sizeof(overlap_lines) / sizeof(overlap_lines[0]));
	expect_rule("6g", text, "O6", "region r1 overlaps region r0");

	/* Rule 6: the exit block of r0 is the entry of r1, which makes outlining move r0's following block into r1. */
	join_lines(text, adjacent_lines, sizeof(adjacent_lines) / sizeof(adjacent_lines[0]));
	expect_rule("6q", text, "O6", "region r1 overlaps region r0");

	/* Rule 6: three levels, each region inside the one before, and siblings with the exit block between them. */
	join_lines(deep, deep_lines, sizeof(deep_lines) / sizeof(deep_lines[0]));
	expect_clean("7c", deep);
	expect_roundtrip("7c round trip", deep);
	join_lines(sibling, sibling_lines, sizeof(sibling_lines) / sizeof(sibling_lines[0]));
	expect_clean("7b", sibling);
	expect_roundtrip("7b round trip", sibling);

	/* Rule 6: the parent of r2 is r1, the narrowest region around it, not r0. */
	edit_text(text, deep, "r2 parent r1", "r2 parent r0");
	expect_rule("6r", text, "O6", "region r2: parent is r0 but the innermost enclosing region is r1");

	/* Rule 6: a region that is not sound is left out, so r1 is not taken to be inside it. */
	edit_text(text, sibling, "blocks [b1,b3)", "blocks [b1,b9)");
	expect_rule("6s", text, "O11", "the block range is not sound");

	/* Rule 6: the nest of the text form with the second region's parent taken away. */
	join_lines(nest, nest_lines, sizeof(nest_lines) / sizeof(nest_lines[0]));
	edit_text(more, nest, "r1 parent r0", "r1 parent -");
	expect_rule("6h", more, "O6", "region r1: parent is none but the innermost enclosing region is r0");

	/* A well-formed nest passes. */
	expect_clean("7 nest", nest);

	/* Rule 6: a nested region whose slots are not among its parent's. */
	edit_text(text, nest, "slots [s1,s3)", "slots [s1,s2)");
	expect_rule("6r slots", text, "O6", "region r1 overlaps region r0");

	/* Rule 6: apart regions that share a slot, and ones that share a register (r1 then uses it outside its own range too). */
	join_lines(sibling, sibling_lines, sizeof(sibling_lines) / sizeof(sibling_lines[0]));
	edit_text(more, sibling, "func $main global () -> i32 {", "func $main global () -> i32 {\n  slot s0 size 4 align 4 local");
	edit_text(text, more, "blocks [b1,b3) slots [s0,s0)", "blocks [b1,b3) slots [s0,s1)");
	edit_text(more, text, "blocks [b4,b6) slots [s0,s0)", "blocks [b4,b6) slots [s0,s1)");
	expect_rule("6g slots", more, "O6", "region r1 overlaps region r0");
	edit_text(text, sibling, "  br b1\nb1:\n  br b2\n", "  br b1\nb1:\n  v1 = const.i32 1\n  br b2\n");
	edit_text(more, text, "blocks [b1,b3) slots [s0,s0) vregs [v1,v1)", "blocks [b1,b3) slots [s0,s0) vregs [v1,v2)");
	edit_text(text, more, "blocks [b4,b6) slots [s0,s0) vregs [v1,v1)", "blocks [b4,b6) slots [s0,s0) vregs [v1,v2)");
	expect_count("6g vregs", text, "O6", 1, 2);


	/* Rule 6: an empty slot range of one region inside the slot range of another, when the blocks are apart, shares nothing. */
	edit_text(more, sibling, "func $main global () -> i32 {", "func $main global () -> i32 {\n  slot s0 size 4 align 4 local\n  slot s1 size 4 align 4 local");
	edit_text(text, more, "blocks [b1,b3) slots [s0,s0)", "blocks [b1,b3) slots [s0,s2)");
	edit_text(more, text, "blocks [b4,b6) slots [s0,s0)", "blocks [b4,b6) slots [s1,s1)");
	expect_clean("7k", more);

	/* Rule 6: a region that begins at the same block as the one around it is not inside it; its parent then has no region around it. */
	edit_text(text, deep, "r1 parent r0 blocks [b2,b5)", "r1 parent r0 blocks [b1,b5)");
	expect_count("6v", text, "O6", 2, 2);

	/* Rule 6: a region that ends at the exit block of the one around it is not inside it either. */
	edit_text(text, deep, "r1 parent r0 blocks [b2,b5)", "r1 parent r0 blocks [b2,b6)");
	expect_count("6v end", text, "O6", 2, 2);

	/* Rule 6: the same with the first region numbered after the second, and an exit block that is the next entry. */
	edit_text(text, deep, "r1 parent r0 blocks [b2,b5)", "r1 parent - blocks [b1,b6)");
	edit_text(more, text, "r0 parent - blocks [b1,b6)", "r0 parent - blocks [b1,b5)");
	edit_text(text, more, "r2 parent r1", "r2 parent r0");
	expect_rule("6w", text, "O6", "region r1 overlaps region r0");
	join_lines(text, adjacent_lines, sizeof(adjacent_lines) / sizeof(adjacent_lines[0]));
	edit_text(more, text, "r0 parent - blocks [b1,b3)", "r0 parent - blocks [b3,b5)");
	edit_text(text, more, "r1 parent - blocks [b3,b5)", "r1 parent - blocks [b1,b3)");
	expect_rule("6q reversed", text, "O6", "region r1 overlaps region r0");

	/* Rule 6: a region numbered before the one around it has to have its slots and registers inside it, and its parent is still the one around it. */
	edit_text(more, sibling, "func $main global () -> i32 {", "func $main global () -> i32 {\n  slot s0 size 4 align 4 local\n  slot s1 size 4 align 4 local");
	edit_text(text, more, "r0 parent - blocks [b1,b3) slots [s0,s0)", "r0 parent - blocks [b2,b5) slots [s0,s1)");
	edit_text(more, text, "r1 parent - blocks [b4,b6) slots [s0,s0)", "r1 parent - blocks [b1,b6) slots [s1,s2)");
	expect_count("6w slots", more, "O6", 2, 2);
	edit_text(text, sibling, "r0 parent - blocks [b1,b3)", "r0 parent - blocks [b2,b5)");
	edit_text(more, text, "r1 parent - blocks [b4,b6)", "r1 parent - blocks [b1,b6)");
	expect_count("6w parent", more, "O6", 1, 1);

	/* Rule 6: slot ranges that touch but share no slot are apart. */
	edit_text(more, sibling, "func $main global () -> i32 {", "func $main global () -> i32 {\n  slot s0 size 4 align 4 local\n  slot s1 size 4 align 4 local");
	edit_text(text, more, "blocks [b1,b3) slots [s0,s0)", "blocks [b1,b3) slots [s0,s1)");
	edit_text(more, text, "blocks [b4,b6) slots [s0,s0)", "blocks [b4,b6) slots [s1,s2)");
	expect_clean("7n", more);

	/* Rule 6: a nested region whose registers are not among its parent's. */
	edit_text(text, nest, "vregs [v2,v6)", "vregs [v2,v5)");
	edit_text(more, text, "vregs [v3,v5)", "vregs [v3,v6)");
	expect_count("6r vregs", more, "O6", 1, 3);

	/* Rule 6: a region that is not sound does not make a sibling overlap, and a parent that is not sound is not compared. */
	join_lines(text, overlap_lines, sizeof(overlap_lines) / sizeof(overlap_lines[0]));
	edit_text(more, text, "blocks [b1,b3) slots [s0,s0)", "blocks [b1,b3) slots [s0,s5)");
	expect_rule("6s overlap", more, "O11", "the slot range is not sound");
	edit_text(text, sibling, "blocks [b1,b3)", "blocks [b1,b9)");
	edit_text(more, text, "r1 parent - blocks [b4,b6)", "r1 parent r0 blocks [b4,b6)");
	expect_rule("6s parent", more, "O11", "the block range is not sound");
}

/* Regions made with the API that the text form cannot write. */
static void
test_region_api(void)
{
	struct ir_module module;
	struct zc_diag diag;
	char *buffer;
	size_t size;
	FILE *stream;
	struct ir_func *func;
	unsigned long errors;
	unsigned long before;

	/* Rule 7: a thread count that is an i64 register made outside the range is not an i32. */
	open_module(&module, &diag, &buffer, &size, &stream);
	build_api_function(&module, 1);
	before = check_failures;
	CHECK_I64(ir_verify(&module, &diag), -1);
	fflush(stream);
	CHECK_U64(diag.error_count, 1);
	CHECK_U64(count_text(buffer, "IR verify O7:"), 1);
	CHECK(strstr(buffer, "num_threads is not an i32 register") != NULL);
	if (check_failures != before)
		printf("case 6t\n%s", buffer);

	close_module(&module, &buffer, stream);

	/*
	 * Expected from rule 9 and the comment of IR_SWITCH: a switch with no
	 * table is the verifier's rule 14 (V14), and the region rules do not
	 * read the table, so there is nothing more and no read outside memory
	 * (the address sanitizer would stop the run).
	 */
	open_module(&module, &diag, &buffer, &size, &stream);
	func = build_api_function(&module, 2);
	CHECK(func != NULL);
	before = check_failures;
	CHECK_I64(ir_verify(&module, &diag), -1);
	fflush(stream);
	errors = diag.error_count;
	CHECK_U64(errors, 1);
	CHECK_U64(count_text(buffer, "IR verify V14:"), 1);
	CHECK(strstr(buffer, "switch without a table") != NULL);
	CHECK_U64(count_text(buffer, "IR verify O"), 0);
	if (check_failures != before)
		printf("case 6u\n%s", buffer);

	close_module(&module, &buffer, stream);
}


/* What a test changes in the region of the base function made with the API. */
enum tweak {
	TWEAK_TASK_PRIORITY_INSIDE,
	TWEAK_TASK_FINAL_INSIDE,
	TWEAK_TASK_CLEAN,
	TWEAK_PARALLEL_COPIES,
	TWEAK_UNKNOWN_KIND,
	TWEAK_PARENT_PAST_END,
	TWEAK_PARENT_SELF,
	TWEAK_BLOCK_OPERAND,
	TWEAK_REGISTER_OUT_OF_TABLE,
	TWEAK_GLOBAL_OPERAND,
	TWEAK_VREG_END_PAST
};

/* Changes the region of a fresh API function as the tweak says, verifies, and checks the rule, the words and the error count. */
static void
check_tweak(
	const char *name,
	enum tweak which,
	const char *rule,
	const char *words)
{
	struct ir_module module;
	struct zc_diag diag;
	char *buffer;
	size_t size;
	FILE *stream;
	struct ir_func *func;
	struct ir_omp_region *region;
	struct ir_omp_copy *copy;
	char marker[32];
	unsigned long before;

	open_module(&module, &diag, &buffer, &size, &stream);
	func = build_api_function(&module, 0);
	region = zc_vec_at(&func->omp_regions, 0);
	switch (which) {
	case TWEAK_TASK_PRIORITY_INSIDE:
		region->kind = IR_OMP_TASK;
		region->priority = ir_opd_vreg(3);
		break;
	case TWEAK_TASK_FINAL_INSIDE:
		region->kind = IR_OMP_TASK;
		region->final_value = ir_opd_vreg(3);
		break;
	case TWEAK_TASK_CLEAN:
		region->kind = IR_OMP_TASK;
		region->priority = ir_opd_imm(5);
		region->final_value = ir_opd_vreg(1);
		copy = zc_vec_push(&region->copies);
		memset(copy, 0, sizeof(*copy));
		copy->private_slot = 1;
		copy->size = 4;
		copy->align = 4;
		copy->copy_func = IR_NONE;
		break;
	case TWEAK_PARALLEL_COPIES:
		copy = zc_vec_push(&region->copies);
		memset(copy, 0, sizeof(*copy));
		copy->size = 4;
		break;
	case TWEAK_UNKNOWN_KIND:
		region->kind = (enum ir_omp_kind)7;
		break;
	case TWEAK_PARENT_PAST_END:
		region->parent = 1;
		break;
	case TWEAK_PARENT_SELF:
		region->parent = 0;
		break;
	case TWEAK_BLOCK_OPERAND:
		region->num_threads = ir_opd_block(0);
		break;
	case TWEAK_REGISTER_OUT_OF_TABLE:
		region->if_value = ir_opd_vreg(99);
		break;
	case TWEAK_GLOBAL_OPERAND:
		region->num_threads = ir_opd_global(func->symbol, 0);
		break;
	case TWEAK_VREG_END_PAST:
		region->vreg_end = func->vreg_count + 2;
		break;
	}

	before = check_failures;
	if (rule == NULL) {
		CHECK_I64(ir_verify(&module, &diag), 0);
		CHECK_U64(diag.error_count, 0);
	} else {
		CHECK_I64(ir_verify(&module, &diag), -1);
		fflush(stream);
		sprintf(marker, "IR verify %s:", rule);
		CHECK_U64(diag.error_count, 1);
		CHECK_U64(count_text(buffer, marker), 1);
		CHECK(strstr(buffer, words) != NULL);
	}

	fflush(stream);
	if (check_failures != before)
		printf("case %s\n%s", name, buffer);

	close_module(&module, &buffer, stream);
}

/* Regions the text form cannot write: tasks, an unknown kind, a parent that is no region, operands of the wrong kind. */
static void
test_region_tweaks(void)
{
	/* Rule 7: a task's priority and final value are made outside, like the thread count. */
	check_tweak("task priority", TWEAK_TASK_PRIORITY_INSIDE, "O7", "priority is made inside the region");
	check_tweak("task final", TWEAK_TASK_FINAL_INSIDE, "O7", "final_value is made inside the region");

	/* A task with an immediate priority, an outside register and a copy passes (the copies of a task are not checked here). */
	check_tweak("task clean", TWEAK_TASK_CLEAN, NULL, NULL);

	/* Rule 11: a parallel region has no copies, and the kind is one of the two. */
	check_tweak("parallel copies", TWEAK_PARALLEL_COPIES, "O11", "a parallel region has copies");
	check_tweak("unknown kind", TWEAK_UNKNOWN_KIND, "O11", "unknown kind 7");

	/* Rule 6: the parent is a region of the function other than the region itself. */
	check_tweak("parent past the end", TWEAK_PARENT_PAST_END, "O6", "parent r1 is not a region of the function");
	check_tweak("parent self", TWEAK_PARENT_SELF, "O6", "parent r0 is not a region of the function");

	/* Rule 7: a clause operand is none, an immediate or a register. */
	check_tweak("block operand", TWEAK_BLOCK_OPERAND, "O7", "num_threads is not a register, an immediate or none");
	check_tweak("global operand", TWEAK_GLOBAL_OPERAND, "O7", "num_threads is not a register, an immediate or none");
	/* Rule 11: the register end is at most the number the next register gets. */
	check_tweak("register end past", TWEAK_VREG_END_PAST, "O11", "the register range is not sound");
	check_tweak("register out of the table", TWEAK_REGISTER_OUT_OF_TABLE, "O7", "if_value is not an i32 register");
}

/* A module that still has a region stops the later passes at their entry. */
static void
test_entry_rule(void)
{
	struct ir_module module;
	struct zc_diag diag;
	char *buffer;
	size_t size;
	FILE *stream;
	struct ir_func *func;
	char text[TEXT_MAX];

	/*
	 * Expected from rule 8 in ir/ir.h: the optimizer (at either level),
	 * the lowering and the code generator each stop a module whose function
	 * holds a region.
	 */
	join_lines(text, base_lines, sizeof(base_lines) / sizeof(base_lines[0]));
	open_module(&module, &diag, &buffer, &size, &stream);
	CHECK_I64(ir_parse(text, strlen(text), "omp.ir", &module), 0);
	CHECK(entry_aborts(&module, 0));
	CHECK(entry_aborts(&module, 1));
	CHECK(entry_aborts(&module, 2));
	CHECK(entry_aborts(&module, 3));
	close_module(&module, &buffer, stream);

	/* A task region has no text form yet: printing one is an internal error. */
	open_module(&module, &diag, &buffer, &size, &stream);
	func = build_api_function(&module, 0);
	((struct ir_omp_region *)zc_vec_at(&func->omp_regions, 0))->kind = IR_OMP_TASK;
	CHECK(entry_aborts(&module, 4));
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
	test_text_roundtrip();
	test_text_errors();
	test_region_rules();
	test_region_nesting();
	test_region_api();
	test_region_tweaks();
	test_entry_rule();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_omp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
