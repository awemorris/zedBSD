/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of linear scan register allocation.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "tests/unit/cg_fake.h"

/*
 * The most outputs a run of a function of these tests produces.
 */
#define RUN_OUTPUT_LIMIT	20000U

/*
 * The text of one block, kept here between calls of block_text.
 */
static struct zc_buf text_buffer;

/*
 * The outputs of the runs of a function before and after allocation.
 */
static int64_t outputs_before[RUN_OUTPUT_LIMIT];
static int64_t outputs_after[RUN_OUTPUT_LIMIT];

/* Starts an empty function named f. */
static void
make_function(
	struct zc_arena *arena,
	struct cg_func *func)
{
	/* A function with its arena. */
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

/* Appends jnz condition, target and then br otherwise: the two terminators of a conditional branch. */
static void
append_branch(
	struct cg_block *block,
	cg_reg condition,
	uint32_t target,
	uint32_t otherwise)
{
	struct cg_inst *inst;

	/* jnz condition, target */
	inst = cg_append(block, FAKE_JNZ, 2, NULL);
	inst->op[0] = cg_opd_reg(condition, 8);
	inst->op[1] = cg_opd_block(target);

	/* br otherwise */
	inst = cg_append(block, FAKE_BR, 1, NULL);
	inst->op[0] = cg_opd_block(otherwise);
}

/* Appends call of the first symbol. */
static void
append_call(
	struct cg_block *block)
{
	struct cg_inst *inst;

	/* call $1 */
	inst = cg_append(block, FAKE_CALL, 1, NULL);
	inst->op[0] = cg_opd_sym(1, 0, CG_REF_CALL);
}

/* Appends the first n of v0..: li v, 1 .. li v, n with n new registers; returns the first of them. */
static cg_reg
append_values(
	struct cg_func *func,
	struct cg_block *block,
	unsigned count)
{
	cg_reg first;
	cg_reg reg;
	unsigned number;

	/* Makes the registers and sets each to its own number plus one. */
	first = CG_REG_NONE;
	for (number = 0;
	     number < count;
	     number++) {
		reg = cg_vreg_new(func, 0);
		if (number == 0)
			first = reg;

		append_li(block, reg, (int64_t)number + 1);
	}

	/* Succeeded: the first register. */
	return first;
}

/* Writes the name of an opcode of the test machine. */
static const char *
opcode_name(
	uint32_t opcode)
{
	static const char *const names[] = {
		"?", "mov", "li", "add", "sub", "mul", "addt", "ld", "st", "call", "jnz", "br", "cbr", "ret", "out", "lea"
	};

	/* An opcode past the table is not one of the machine's. */
	if (opcode >= ZC_COUNTOF(names))
		return "?";

	/* Succeeded: the mnemonic. */
	return names[opcode];
}

/* Writes one operand of a block's text. */
static void
dump_operand(
	const struct cg_operand *operand)
{
	/* Each kind of operand has its own spelling. */
	switch (operand->kind) {
	case CG_OPD_REG:
		if (cg_reg_is_virtual(operand->u.reg))
			zc_buf_printf(&text_buffer, "v%lu", (unsigned long)(operand->u.reg - CG_VREG_BASE));
		else
			zc_buf_printf(&text_buffer, "r%lu", (unsigned long)operand->u.reg);
		break;

	case CG_OPD_IMM:
		zc_buf_printf(&text_buffer, "%ld", (long)operand->u.imm);
		break;

	case CG_OPD_MEM:
		/* A slot is written s<number>, a register base as r<number>, then the displacement when there is one. */
		zc_buf_putc(&text_buffer, '[');
		if (operand->u.mem.slot >= 0)
			zc_buf_printf(&text_buffer, "s%ld", (long)operand->u.mem.slot);
		else
			zc_buf_printf(&text_buffer, "r%lu", (unsigned long)operand->u.mem.base);

		if (operand->u.mem.index != CG_REG_NONE)
			zc_buf_printf(&text_buffer, "+r%lu*%u", (unsigned long)operand->u.mem.index, operand->u.mem.scale);

		if (operand->u.mem.disp != 0)
			zc_buf_printf(&text_buffer, "%+ld", (long)operand->u.mem.disp);

		zc_buf_putc(&text_buffer, ']');
		break;

	case CG_OPD_SYM:
		zc_buf_printf(&text_buffer, "$%lu", (unsigned long)operand->u.sym.symbol);
		break;

	case CG_OPD_BLOCK:
		zc_buf_printf(&text_buffer, "b%lu", (unsigned long)operand->u.block);
		break;

	case CG_OPD_NONE:
		break;
	}
}

/*
 * Returns the instructions of a block as text, one per line, like
 * "add r1, r2, r3" and "st [s0], r5".  The text lives until the next call.
 */
static const char *
block_text(
	const struct cg_block *block)
{
	const struct cg_inst *inst;
	uint32_t inst_number;
	unsigned position;

	/* Starts a fresh text. */
	zc_buf_reset(&text_buffer);

	/* Writes each instruction on a line of its own. */
	for (inst_number = 0;
	     inst_number < cg_inst_count(block);
	     inst_number++) {
		inst = cg_inst_at(block, inst_number);
		zc_buf_puts(&text_buffer, opcode_name(inst->opcode));

		for (position = 0;
		     position < inst->operand_count;
		     position++) {
			if (position == 0)
				zc_buf_putc(&text_buffer, ' ');
			else
				zc_buf_puts(&text_buffer, ", ");

			dump_operand(&inst->op[position]);
		}

		zc_buf_putc(&text_buffer, '\n');
	}

	/* Ends the text with a NUL so that it is a string. */
	zc_buf_putc(&text_buffer, 0);

	/* Succeeded: the text. */
	return (const char *)text_buffer.data;
}

/* Computes the control flow and allocates with a machine description, reporting any message to stderr; returns the status. */
static int
allocate_with(
	struct cg_func *func,
	const struct cg_target_ops *ops,
	int optimize)
{
	struct zc_diag diag;

	/* The flow comes first, then the allocation. */
	zc_diag_init(&diag, "test_cg_ra", stderr);
	cg_func_compute_cfg(func, ops);

	/* Succeeded or not: the status of the allocation. */
	return cg_allocate(func, ops, optimize, &diag);
}

/* Computes the control flow and allocates for the test machine; returns the status. */
static int
allocate(
	struct cg_func *func,
	int optimize)
{
	int status;

	/* The test machine's own description. */
	status = allocate_with(func, &cg_fake_ops, optimize);

	/* Succeeded or not: the status of the allocation. */
	return status;
}

/*
 * A machine description like the test machine's whose add defines its
 * result early, before the instruction reads its operands.
 */
static struct cg_target_ops early_ops;

/*
 * Machine descriptions like the test machine's in one respect each: the
 * load-immediate also writes register 1, and a call also destroys
 * register 4.
 */
static struct cg_target_ops implicit_def_ops;
static struct cg_target_ops wide_call_ops;

/* Registers the wide call destroys. */
static const cg_reg wide_clobbers[] = { 1, 2, 4, CG_REG_NONE };

/* Registers the load-immediate writes besides its result. */
static const cg_reg immediate_defs[] = { 1, CG_REG_NONE };

/* Makes the load-immediate write register 1 too. */
static void
implicit_def_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	/* Takes the test machine's answer and adds the written register. */
	cg_fake_ops.operand_info(inst, info);
	if (inst->opcode == FAKE_LI)
		info->implicit_defs = immediate_defs;
}

/* Makes the call destroy register 4 too. */
static void
wide_call_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	/* Takes the test machine's answer and widens the destroyed set. */
	cg_fake_ops.operand_info(inst, info);
	if (inst->opcode == FAKE_CALL)
		info->clobbers = wide_clobbers;
}

/* Marks the result of the add as an early definition. */
static void
early_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	/* Takes the test machine's answer and makes the add's result early. */
	cg_fake_ops.operand_info(inst, info);
	if (inst->opcode == FAKE_ADD)
		info->flags[0] = CG_DEF | CG_EARLY_DEF;
}

/* Counts the spill slots of a function. */
static unsigned
spill_slot_count(
	const struct cg_func *func)
{
	uint32_t slot_number;
	unsigned count;

	/* Counts the slots made by the allocator. */
	count = 0;
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		if (cg_slot_at(func, slot_number)->is_spill)
			count++;
	}

	/* Succeeded: the count. */
	return count;
}

/* Counts the virtual registers left in a function's operands. */
static unsigned
virtual_operand_count(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;
	unsigned count;

	/* Looks at every register and every base and index register. */
	count = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);

			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				if (inst->op[position].kind == CG_OPD_REG && cg_reg_is_virtual(inst->op[position].u.reg))
					count++;

				if (inst->op[position].kind == CG_OPD_MEM && cg_reg_is_virtual(inst->op[position].u.mem.base))
					count++;

				if (inst->op[position].kind == CG_OPD_MEM && cg_reg_is_virtual(inst->op[position].u.mem.index))
					count++;
			}
		}
	}

	/* Succeeded: the count. */
	return count;
}

/*
 * Runs a function before and after allocation and tells whether the two runs
 * print the same values: 1 or 0.  The function is allocated by this call.
 */
static int
same_outputs_after_allocation(
	struct cg_func *func,
	int optimize)
{
	int64_t args[2];
	unsigned count_before;
	unsigned count_after;
	int status_before;
	int status_after;
	int status;

	/* Runs the function with virtual registers. */
	args[0] = 1000;
	args[1] = -7;
	count_before = 0;
	count_after = 0;
	status_before = cg_fake_run(func, args, 2, outputs_before, &count_before, RUN_OUTPUT_LIMIT);

	/* Allocates and runs it again with physical registers and spill slots. */
	status = allocate(func, optimize);
	if (status != 0)
		return 0;

	status_after = cg_fake_run(func, args, 2, outputs_after, &count_after, RUN_OUTPUT_LIMIT);

	/* Both runs must have returned and printed the same values. */
	if (status_before != 0 || status_after != 0)
		return 0;

	if (count_before != count_after)
		return 0;

	if (memcmp(outputs_before, outputs_after, count_before * sizeof(int64_t)) != 0)
		return 0;

	/* Succeeded: the allocation did not change the program's behavior. */
	return 1;
}

/* Checks ra no pressure. */
static void
test_ra_no_pressure(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	cg_reg first;
	cg_reg sum_left;
	cg_reg sum_right;
	cg_reg total;

	/* Four values live at once fit the four registers: no spill. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 4);
	sum_left = cg_vreg_new(&func, 0);
	sum_right = cg_vreg_new(&func, 0);
	total = cg_vreg_new(&func, 0);
	append_op3(block, FAKE_ADD, sum_left, first, first + 1);
	append_op3(block, FAKE_ADD, sum_right, first + 2, first + 3);
	append_op3(block, FAKE_ADD, total, sum_left, sum_right);
	append_out(block, total);
	append_return(block);
	CHECK_U64(same_outputs_after_allocation(&func, 0), 1);

	/* The registers go in the order the class prefers, and a result takes the register of an operand that ended. */
	CHECK_U64(spill_slot_count(&func), 0);
	CHECK_U64(cg_slot_count(&func), 0);
	CHECK_U64(virtual_operand_count(&func), 0);
	CHECK_STR(block_text(block),
		  "li r1, 1\n"
		  "li r2, 2\n"
		  "li r3, 3\n"
		  "li r4, 4\n"
		  "add r1, r1, r2\n"
		  "add r2, r3, r4\n"
		  "add r1, r1, r2\n"
		  "out r1\n"
		  "li r1, 0\n"
		  "ret\n");

	/* Registers 3 and 4 are callee-saved, so the function must save them; there is no call. */
	CHECK_U64(func.used_callee_saved, (1U << 3) | (1U << 4));
	CHECK_U64(func.has_calls, 0);
	drop_function(&arena, &func);
}

/* Checks ra pressure spill. */
static void
test_ra_pressure_spill(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	cg_reg first;
	cg_reg results[5];

	/* Six values live together over four registers, each defined once and read once.  A value costs its references per position it covers (2 to the 20th times that, in integers), so the longest one is the cheapest to give up: the fifth value (v4, 262144) takes the register of v0 (174762), and the sixth (v5, 349525) that of v2 (209715, which ends later than v1 at the same cost). */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 6);
	results[0] = cg_vreg_new(&func, 0);
	results[1] = cg_vreg_new(&func, 0);
	results[2] = cg_vreg_new(&func, 0);
	results[3] = cg_vreg_new(&func, 0);
	results[4] = cg_vreg_new(&func, 0);
	append_op3(block, FAKE_ADD, results[0], first, first + 1);
	append_op3(block, FAKE_ADD, results[1], first + 2, first + 3);
	append_op3(block, FAKE_ADD, results[2], first + 4, first + 5);
	append_op3(block, FAKE_ADD, results[3], results[0], results[1]);
	append_op3(block, FAKE_ADD, results[4], results[3], results[2]);
	append_out(block, results[4]);
	append_return(block);
	CHECK_U64(same_outputs_after_allocation(&func, 0), 1);
	CHECK_U64(spill_slot_count(&func), 2);
	CHECK_U64(cg_slot_count(&func), 2);
	CHECK_U64(cg_slot_at(&func, 0)->size, 8);
	CHECK_U64(cg_slot_at(&func, 0)->align, 8);
	CHECK_U64(cg_slot_at(&func, 0)->is_spill, 1);
	CHECK_U64(cg_slot_at(&func, 1)->is_spill, 1);
	CHECK_U64(virtual_operand_count(&func), 0);
	CHECK_STR(block_text(block),
		  "li r5, 1\n"
		  "st [s0], r5\n"
		  "li r2, 2\n"
		  "li r5, 3\n"
		  "st [s1], r5\n"
		  "li r4, 4\n"
		  "li r1, 5\n"
		  "li r3, 6\n"
		  "ld r5, [s0]\n"
		  "add r2, r5, r2\n"
		  "ld r5, [s1]\n"
		  "add r4, r5, r4\n"
		  "add r1, r1, r3\n"
		  "add r2, r2, r4\n"
		  "add r1, r2, r1\n"
		  "out r1\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);

	/* A short interval that starts while four long ones hold the registers takes the register of the cheapest to give up, the one that covers the most positions for its two references, which goes to memory. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 5);
	append_out(block, first + 4);
	append_out(block, first + 1);
	append_out(block, first + 2);
	append_out(block, first + 3);
	append_out(block, first);
	append_return(block);
	CHECK_U64(same_outputs_after_allocation(&func, 0), 1);
	CHECK_U64(spill_slot_count(&func), 1);
	CHECK_STR(block_text(block),
		  "li r5, 1\n"
		  "st [s0], r5\n"
		  "li r2, 2\n"
		  "li r3, 3\n"
		  "li r4, 4\n"
		  "li r1, 5\n"
		  "out r1\n"
		  "out r2\n"
		  "out r3\n"
		  "out r4\n"
		  "ld r5, [s0]\n"
		  "out r5\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);

	/* Of the active intervals that cost the same to spill, the one that ends last is given up: v0, v1 and v2 cost 174762 each and v2 ends last. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 5);
	results[0] = cg_vreg_new(&func, 0);
	append_out(block, first + 4);
	append_out(block, first);
	append_out(block, first + 1);
	append_op3(block, FAKE_ADD, results[0], first + 2, first + 3);
	append_out(block, results[0]);
	append_return(block);
	CHECK_U64(same_outputs_after_allocation(&func, 0), 1);
	CHECK_STR(block_text(block),
		  "li r1, 1\n"
		  "li r2, 2\n"
		  "li r5, 3\n"
		  "st [s0], r5\n"
		  "li r4, 4\n"
		  "li r3, 5\n"
		  "out r3\n"
		  "out r1\n"
		  "out r2\n"
		  "ld r5, [s0]\n"
		  "add r1, r5, r4\n"
		  "out r1\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);

	/* The four active intervals cost 209715 each and the current one 262144: the active one that ends last (v3) is given up. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 5);
	results[0] = cg_vreg_new(&func, 0);
	append_out(block, first);
	append_out(block, first + 1);
	append_out(block, first + 2);
	append_op3(block, FAKE_ADD, results[0], first + 3, first + 4);
	append_out(block, results[0]);
	append_return(block);
	CHECK_U64(same_outputs_after_allocation(&func, 0), 1);
	CHECK_STR(block_text(block),
		  "li r1, 1\n"
		  "li r2, 2\n"
		  "li r3, 3\n"
		  "li r5, 4\n"
		  "st [s0], r5\n"
		  "li r4, 5\n"
		  "out r1\n"
		  "out r2\n"
		  "out r3\n"
		  "ld r5, [s0]\n"
		  "add r1, r5, r4\n"
		  "out r1\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);
}

/* Checks ra call crossing. */
static void
test_ra_call_crossing(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	cg_reg kept;
	cg_reg result;
	cg_reg sum;
	cg_reg first;

	/* A value that lives across a call goes to a callee-saved register; the result copied out of register 1 takes register 1 again and the copy disappears. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	kept = cg_vreg_new(&func, 0);
	result = cg_vreg_new(&func, 0);
	sum = cg_vreg_new(&func, 0);
	append_li(block, kept, 7);
	append_li(block, 1, 1);
	append_li(block, 2, 2);
	append_call(block);
	append_mov(block, result, 1);
	append_op3(block, FAKE_ADD, sum, kept, result);
	append_out(block, sum);
	append_return(block);
	CHECK_U64(same_outputs_after_allocation(&func, 0), 1);
	CHECK_U64(spill_slot_count(&func), 0);
	CHECK_STR(block_text(block),
		  "li r3, 7\n"
		  "li r1, 1\n"
		  "li r2, 2\n"
		  "call $1\n"
		  "add r1, r3, r1\n"
		  "out r1\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);

	/* Three values across a call: only two callee-saved registers exist, so the one that ends last goes to memory. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 3);
	append_call(block);
	append_out(block, first);
	append_out(block, first + 1);
	append_out(block, first + 2);
	append_return(block);
	CHECK_U64(allocate(&func, 0), 0);
	CHECK_U64(spill_slot_count(&func), 1);
	CHECK_STR(block_text(block),
		  "li r3, 1\n"
		  "li r4, 2\n"
		  "li r5, 3\n"
		  "st [s0], r5\n"
		  "call $1\n"
		  "out r3\n"
		  "out r4\n"
		  "ld r5, [s0]\n"
		  "out r5\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);

	/* A register a call destroys without reading it is out of reach of a value that lives across the call: with register 4 destroyed too, only register 3 is left and the second value goes to memory. */
	wide_call_ops = cg_fake_ops;
	wide_call_ops.operand_info = wide_call_operand_info;
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 3);
	append_call(block);
	append_out(block, first);
	append_out(block, first + 1);
	append_out(block, first + 2);
	append_return(block);
	CHECK_U64(allocate_with(&func, &wide_call_ops, 0), 0);
	CHECK_U64(spill_slot_count(&func), 2);
	CHECK_STR(block_text(block),
		  "li r3, 1\n"
		  "li r5, 2\n"
		  "st [s0], r5\n"
		  "li r5, 3\n"
		  "st [s1], r5\n"
		  "call $1\n"
		  "out r3\n"
		  "ld r5, [s0]\n"
		  "out r5\n"
		  "ld r5, [s1]\n"
		  "out r5\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);
}

/* Checks ra fixed conflict. */
static void
test_ra_fixed_conflict(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst *inst;
	cg_reg value;
	cg_reg sum;

	/* Register 1 is set and read while `value` is alive, so `value` may not have it; the sum starts after the read and may. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	value = cg_vreg_new(&func, 0);
	sum = cg_vreg_new(&func, 0);
	append_li(block, value, 5);
	append_li(block, 1, 9);
	inst = cg_append(block, FAKE_ADD, 3, NULL);
	inst->op[0] = cg_opd_reg(sum, 8);
	inst->op[1] = cg_opd_reg(value, 8);
	inst->op[2] = cg_opd_reg(1, 8);
	append_out(block, sum);
	append_return(block);
	CHECK_U64(same_outputs_after_allocation(&func, 0), 1);
	CHECK_STR(block_text(block),
		  "li r2, 5\n"
		  "li r1, 9\n"
		  "add r1, r2, r1\n"
		  "out r1\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);

	/* A value that is written and never read, by an instruction that writes register 1 too, may not take register 1: the two writes happen together. */
	implicit_def_ops = cg_fake_ops;
	implicit_def_ops.operand_info = implicit_def_operand_info;
	make_function(&arena, &func);
	block = cg_block_new(&func);
	value = cg_vreg_new(&func, 0);
	append_li(block, value, 5);
	append_return(block);
	CHECK_U64(allocate_with(&func, &implicit_def_ops, 0), 0);
	CHECK_STR(block_text(block),
		  "li r2, 5\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);
}

/* Checks ra hint. */
static void
test_ra_hint(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	cg_reg value;
	cg_reg first;
	cg_reg copy;

	/* A value copied from register 2 takes register 2 when optimizing, which makes the copy a no-op that is removed; without optimizing it takes register 1. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	value = cg_vreg_new(&func, 0);
	append_mov(block, value, 2);
	append_out(block, value);
	append_return(block);
	CHECK_U64(allocate(&func, 1), 0);
	CHECK_STR(block_text(block),
		  "out r2\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);

	make_function(&arena, &func);
	block = cg_block_new(&func);
	value = cg_vreg_new(&func, 0);
	append_mov(block, value, 2);
	append_out(block, value);
	append_return(block);
	CHECK_U64(allocate(&func, 0), 0);
	CHECK_STR(block_text(block),
		  "mov r1, r2\n"
		  "out r1\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);

	/* A copy of a value that ends at the copy takes the copied value's register, not the first free one. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 4);
	copy = cg_vreg_new(&func, 0);
	append_out(block, first + 1);
	append_mov(block, copy, first + 3);
	append_out(block, copy);
	append_out(block, first);
	append_out(block, first + 2);
	append_return(block);
	CHECK_U64(same_outputs_after_allocation(&func, 1), 1);
	CHECK_STR(block_text(block),
		  "li r1, 1\n"
		  "li r2, 2\n"
		  "li r3, 3\n"
		  "li r4, 4\n"
		  "out r2\n"
		  "out r4\n"
		  "out r1\n"
		  "out r3\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);

	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 4);
	copy = cg_vreg_new(&func, 0);
	append_out(block, first + 1);
	append_mov(block, copy, first + 3);
	append_out(block, copy);
	append_out(block, first);
	append_out(block, first + 2);
	append_return(block);
	CHECK_U64(same_outputs_after_allocation(&func, 0), 1);
	CHECK_STR(block_text(block),
		  "li r1, 1\n"
		  "li r2, 2\n"
		  "li r3, 3\n"
		  "li r4, 4\n"
		  "out r2\n"
		  "mov r2, r4\n"
		  "out r2\n"
		  "out r1\n"
		  "out r3\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);
}

/* Checks ra tied spill. */
static void
test_ra_tied_spill(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst *inst;
	cg_reg first;
	cg_reg tied;

	/* The tied value is defined first and read last, with five references over 28 positions (187245: the add reads it twice and writes it once), the cheapest of the five values that are live together: it goes to memory when the fifth value (v4, 349525) needs a register, and its two-address instruction reads and writes it through one scratch register. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	tied = cg_vreg_new(&func, 0);
	append_li(block, tied, 5);
	first = append_values(&func, block, 4);
	inst = cg_append(block, FAKE_ADDT, 3, NULL);
	inst->op[0] = cg_opd_reg(tied, 8);
	inst->op[1] = cg_opd_reg(tied, 8);
	inst->op[2] = cg_opd_reg(first, 8);
	append_out(block, first);
	append_out(block, first + 1);
	append_out(block, first + 2);
	append_out(block, first + 3);
	append_out(block, first + 3);
	append_out(block, first + 3);
	append_out(block, first + 3);
	append_out(block, first + 3);
	append_out(block, tied);
	append_return(block);
	CHECK_U64(same_outputs_after_allocation(&func, 0), 1);
	CHECK_STR(block_text(block),
		  "li r5, 5\n"
		  "st [s0], r5\n"
		  "li r2, 1\n"
		  "li r3, 2\n"
		  "li r4, 3\n"
		  "li r1, 4\n"
		  "ld r5, [s0]\n"
		  "addt r5, r5, r2\n"
		  "st [s0], r5\n"
		  "out r2\n"
		  "out r3\n"
		  "out r4\n"
		  "out r1\n"
		  "out r1\n"
		  "out r1\n"
		  "out r1\n"
		  "out r1\n"
		  "ld r5, [s0]\n"
		  "out r5\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);
}

/* Checks ra spill three address. */
static void
test_ra_spill_three_address(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	cg_reg first;
	cg_reg left;
	cg_reg right;
	cg_reg sum;

	/* The two operands and the result all live in memory: the operands are read through scratch registers 5 and 6, the result reuses scratch register 5 and is stored after the instruction.  The three are defined first and read last, with two or three references over 18 to 24 positions (116508 to 131072), so they are the ones given up when the four values that follow need registers (262144 each). */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	left = cg_vreg_new(&func, 0);
	right = cg_vreg_new(&func, 0);
	sum = cg_vreg_new(&func, 0);
	append_li(block, left, 5);
	append_li(block, right, 6);
	append_op3(block, FAKE_ADD, sum, left, right);
	first = append_values(&func, block, 4);
	append_out(block, first);
	append_out(block, first + 1);
	append_out(block, first + 2);
	append_out(block, first + 3);
	append_out(block, sum);
	append_out(block, left);
	append_out(block, right);
	append_return(block);
	CHECK_U64(same_outputs_after_allocation(&func, 0), 1);
	CHECK_U64(spill_slot_count(&func), 3);
	CHECK_STR(block_text(block),
		  "li r5, 5\n"
		  "st [s0], r5\n"
		  "li r5, 6\n"
		  "st [s1], r5\n"
		  "ld r5, [s0]\n"
		  "ld r6, [s1]\n"
		  "add r5, r5, r6\n"
		  "st [s2], r5\n"
		  "li r4, 1\n"
		  "li r3, 2\n"
		  "li r2, 3\n"
		  "li r1, 4\n"
		  "out r4\n"
		  "out r3\n"
		  "out r2\n"
		  "out r1\n"
		  "ld r5, [s2]\n"
		  "out r5\n"
		  "ld r5, [s0]\n"
		  "out r5\n"
		  "ld r5, [s1]\n"
		  "out r5\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);
}

/* Checks ra scratch limit. */
static void
test_ra_scratch_limit(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst *inst;
	struct zc_diag diag;
	FILE *stream;
	cg_reg first;
	cg_reg second;
	cg_reg third;
	int status;

	/* An instruction that reads three virtual registers of one class is refused by the check that runs before allocation, so the allocator never has to find a third scratch register. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 3);
	second = first + 1;
	third = first + 2;
	inst = cg_append(block, FAKE_ST, 2, NULL);
	inst->op[0] = cg_opd_mem(first, second, 8, 0, 8);
	inst->op[1] = cg_opd_reg(third, 8);
	append_return(block);
	stream = tmpfile();
	zc_diag_init(&diag, "scratch", stream);
	status = cg_verify(&func, &cg_fake_ops, 0, &diag);
	fclose(stream);
	CHECK_I64(status, -1);
	CHECK_U64(diag.error_count, 1);
	drop_function(&arena, &func);

	/* With a physical register as the stored value the instruction reads two and is fine; it allocates, and its base and index are the registers the values were given. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	cg_slot_new(&func, 64, 8);
	first = append_values(&func, block, 2);
	second = first + 1;
	append_li(block, 1, 9);
	inst = cg_append(block, FAKE_ST, 2, NULL);
	inst->op[0] = cg_opd_mem(first, second, 8, 0, 8);
	inst->op[1] = cg_opd_reg(1, 8);
	append_return(block);
	stream = tmpfile();
	zc_diag_init(&diag, "scratch", stream);
	status = cg_verify(&func, &cg_fake_ops, 0, &diag);
	fclose(stream);
	CHECK_I64(status, 0);
	CHECK_U64(allocate(&func, 0), 0);
	CHECK_STR(block_text(block),
		  "li r2, 1\n"
		  "li r3, 2\n"
		  "li r1, 9\n"
		  "st [r2+r3*8], r1\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);

	/* An early definition counts with the registers read: three registers of one class in an add whose result is early are refused, two are not. */
	early_ops = cg_fake_ops;
	early_ops.operand_info = early_operand_info;
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 2);
	third = cg_vreg_new(&func, 0);
	append_op3(block, FAKE_ADD, third, first, first + 1);
	append_return(block);
	stream = tmpfile();
	zc_diag_init(&diag, "scratch", stream);
	status = cg_verify(&func, &early_ops, 0, &diag);
	fclose(stream);
	CHECK_I64(status, -1);
	stream = tmpfile();
	zc_diag_init(&diag, "scratch", stream);
	status = cg_verify(&func, &cg_fake_ops, 0, &diag);
	fclose(stream);
	CHECK_I64(status, 0);
	drop_function(&arena, &func);

	/* An early result may not share a register with an operand that ends at the same instruction: it takes register 3, where an ordinary result would take register 1 that the operand frees. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 2);
	third = cg_vreg_new(&func, 0);
	append_op3(block, FAKE_ADD, third, first, first);
	append_out(block, third);
	append_out(block, first + 1);
	append_return(block);
	CHECK_U64(allocate_with(&func, &early_ops, 0), 0);
	CHECK_STR(block_text(block),
		  "li r1, 1\n"
		  "li r2, 2\n"
		  "add r3, r1, r1\n"
		  "out r3\n"
		  "out r2\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);

	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 2);
	third = cg_vreg_new(&func, 0);
	append_op3(block, FAKE_ADD, third, first, first);
	append_out(block, third);
	append_out(block, first + 1);
	append_return(block);
	CHECK_U64(allocate(&func, 0), 0);
	CHECK_STR(block_text(block),
		  "li r1, 1\n"
		  "li r2, 2\n"
		  "add r1, r1, r1\n"
		  "out r1\n"
		  "out r2\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);

	/* When the operand and the early result both live in memory, the operand is read through scratch register 5 and the result is written through register 6, which the operand's reload does not use.  The early result is live from the read point of the add, so it overlaps its operand; both are defined first and read last, so they are given up for the four values that follow (second costs 190650 and third 110376, against 262144). */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	second = cg_vreg_new(&func, 0);
	third = cg_vreg_new(&func, 0);
	append_li(block, second, 5);
	append_op3(block, FAKE_ADD, third, second, second);
	first = append_values(&func, block, 4);
	append_out(block, first);
	append_out(block, first + 1);
	append_out(block, first + 2);
	append_out(block, first + 3);
	append_out(block, third);
	append_out(block, second);
	append_return(block);
	CHECK_U64(allocate_with(&func, &early_ops, 0), 0);
	CHECK_STR(block_text(block),
		  "li r5, 5\n"
		  "st [s0], r5\n"
		  "ld r5, [s0]\n"
		  "add r6, r5, r5\n"
		  "st [s1], r6\n"
		  "li r3, 1\n"
		  "li r4, 2\n"
		  "li r2, 3\n"
		  "li r1, 4\n"
		  "out r3\n"
		  "out r4\n"
		  "out r2\n"
		  "out r1\n"
		  "ld r5, [s1]\n"
		  "out r5\n"
		  "ld r5, [s0]\n"
		  "out r5\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);
}

/* Checks ra spill before first terminator. */
static void
test_ra_spill_before_first_terminator(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst *inst;
	cg_reg first;
	cg_reg condition;

	/* The register the first terminator reads lives in memory: its reload goes right before that terminator and the two terminators stay together. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	cg_block_new(&func);
	cg_block_new(&func);
	first = append_values(&func, block, 4);
	condition = cg_vreg_new(&func, 0);
	append_li(block, condition, 5);
	append_out(block, first);
	append_out(block, first + 1);
	append_out(block, first + 2);
	append_out(block, first + 3);
	inst = cg_append(block, FAKE_JNZ, 2, NULL);
	inst->op[0] = cg_opd_reg(condition, 8);
	inst->op[1] = cg_opd_block(1);
	inst = cg_append(block, FAKE_BR, 1, NULL);
	inst->op[0] = cg_opd_block(2);
	append_return(cg_block_at(&func, 1));
	append_return(cg_block_at(&func, 2));
	CHECK_U64(allocate(&func, 0), 0);
	CHECK_STR(block_text(block),
		  "li r1, 1\n"
		  "li r2, 2\n"
		  "li r3, 3\n"
		  "li r4, 4\n"
		  "li r5, 5\n"
		  "st [s0], r5\n"
		  "out r1\n"
		  "out r2\n"
		  "out r3\n"
		  "out r4\n"
		  "ld r5, [s0]\n"
		  "jnz r5, b1\n"
		  "br b2\n");
	CHECK_STR(block_text(cg_block_at(&func, 1)),
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);
}

/* Checks ra identity copy only is copy. */
static void
test_ra_identity_copy_only_is_copy(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	cg_reg value;
	cg_reg copy;
	cg_reg doubled;

	/* The copy ends up from register 1 to register 1 and goes; the add whose three operands are all register 1 stays, because it is not marked as a copy. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	value = cg_vreg_new(&func, 0);
	copy = cg_vreg_new(&func, 0);
	doubled = cg_vreg_new(&func, 0);
	append_li(block, value, 3);
	append_mov(block, copy, value);
	append_op3(block, FAKE_ADD, doubled, copy, copy);
	append_out(block, doubled);
	append_return(block);
	CHECK_U64(same_outputs_after_allocation(&func, 0), 1);
	CHECK_STR(block_text(block),
		  "li r1, 3\n"
		  "add r1, r1, r1\n"
		  "out r1\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);
}

/* Checks ra callee saved recorded. */
static void
test_ra_callee_saved_recorded(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	cg_reg first;
	cg_reg sum;

	/* A function that keeps a value across a call uses register 3 and has calls. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 1);
	append_call(block);
	append_out(block, first);
	append_return(block);
	CHECK_U64(allocate(&func, 0), 0);
	CHECK_U64(func.used_callee_saved, 1U << 3);
	CHECK_U64(func.has_calls, 1);
	drop_function(&arena, &func);

	/* Four registers in use record 3 and 4 and neither the caller-saved ones nor the scratch ones. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 6);
	sum = cg_vreg_new(&func, 0);
	append_op3(block, FAKE_ADD, sum, first, first + 1);
	append_op3(block, FAKE_ADD, sum, sum, first + 2);
	append_op3(block, FAKE_ADD, sum, sum, first + 3);
	append_op3(block, FAKE_ADD, sum, sum, first + 4);
	append_op3(block, FAKE_ADD, sum, sum, first + 5);
	append_out(block, sum);
	append_return(block);
	CHECK_U64(allocate(&func, 0), 0);
	CHECK_U64(func.used_callee_saved, (1U << 3) | (1U << 4));
	CHECK_U64(func.has_calls, 0);
	drop_function(&arena, &func);

	/* A function that needs only register 1 saves nothing. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	first = append_values(&func, block, 1);
	append_out(block, first);
	append_return(block);
	CHECK_U64(allocate(&func, 0), 0);
	CHECK_U64(func.used_callee_saved, 0);
	CHECK_U64(func.has_calls, 0);
	drop_function(&arena, &func);
}

/* Checks ra holes. */
static void
test_ra_holes(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	cg_reg kept;
	cg_reg condition;
	cg_reg first;
	unsigned taken;

	/*
	 * A value that is read only in the last block is live in the first and
	 * the last but not in the block between them (reached from the first
	 * and ending in a return).  Four other values live together in that
	 * block, and one of them takes the register of the value, which is in a
	 * hole there: no value goes to memory.  Both ways of the branch are
	 * run.
	 */
	for (taken = 0;
	     taken < 2;
	     taken++) {
		make_function(&arena, &func);
		block = cg_block_new(&func);
		cg_block_new(&func);
		cg_block_new(&func);
		kept = cg_vreg_new(&func, 0);
		condition = cg_vreg_new(&func, 0);
		append_li(block, kept, 9);
		append_li(block, condition, (int64_t)taken);
		append_branch(block, condition, 2, 1);
		first = append_values(&func, cg_block_at(&func, 1), 4);
		append_out(cg_block_at(&func, 1), first);
		append_out(cg_block_at(&func, 1), first + 1);
		append_out(cg_block_at(&func, 1), first + 2);
		append_out(cg_block_at(&func, 1), first + 3);
		append_return(cg_block_at(&func, 1));
		append_out(cg_block_at(&func, 2), kept);
		append_return(cg_block_at(&func, 2));
		CHECK_U64(same_outputs_after_allocation(&func, 0), 1);
		CHECK_U64(spill_slot_count(&func), 0);
		CHECK_STR(block_text(block),
			  taken ? "li r1, 9\n"
				  "li r2, 1\n"
				  "jnz r2, b2\n"
				  "br b1\n"
				: "li r1, 9\n"
				  "li r2, 0\n"
				  "jnz r2, b2\n"
				  "br b1\n");
		CHECK_STR(block_text(cg_block_at(&func, 1)),
			  "li r1, 1\n"
			  "li r2, 2\n"
			  "li r3, 3\n"
			  "li r4, 4\n"
			  "out r1\n"
			  "out r2\n"
			  "out r3\n"
			  "out r4\n"
			  "li r1, 0\n"
			  "ret\n");
		CHECK_STR(block_text(cg_block_at(&func, 2)),
			  "out r1\n"
			  "li r1, 0\n"
			  "ret\n");
		drop_function(&arena, &func);
	}

	/*
	 * A value read after a branch that does not cross the call in the other
	 * arm is not live across the call, so it takes caller-saved register 1
	 * and the function saves no register.
	 */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	cg_block_new(&func);
	cg_block_new(&func);
	kept = cg_vreg_new(&func, 0);
	condition = cg_vreg_new(&func, 0);
	append_li(block, kept, 7);
	append_li(block, condition, 1);
	append_branch(block, condition, 2, 1);
	append_li(cg_block_at(&func, 1), 1, 1);
	append_li(cg_block_at(&func, 1), 2, 2);
	append_call(cg_block_at(&func, 1));
	append_return(cg_block_at(&func, 1));
	append_out(cg_block_at(&func, 2), kept);
	append_return(cg_block_at(&func, 2));
	CHECK_U64(same_outputs_after_allocation(&func, 0), 1);
	CHECK_U64(spill_slot_count(&func), 0);
	CHECK_U64(func.used_callee_saved, 0);
	CHECK_STR(block_text(block),
		  "li r1, 7\n"
		  "li r2, 1\n"
		  "jnz r2, b2\n"
		  "br b1\n");
	CHECK_STR(block_text(cg_block_at(&func, 2)),
		  "out r1\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);
}

/* Checks ra loop weight. */
static void
test_ra_loop_weight(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *entry;
	struct cg_block *body;
	struct cg_block *exit_block;
	struct cg_inst *inst;
	cg_reg heavy_first;
	cg_reg heavy_second;
	cg_reg looped;
	cg_reg outside;
	cg_reg inner;
	cg_reg condition;
	unsigned count;

	/*
	 * Two values are live across a loop and a third starts inside it with no
	 * register left.  The one the loop reads costs 11 references (1 + 10)
	 * over 37 positions (311738), the one that is read twice after the loop 3
	 * references over 38 (82782), the two that are read five times before the
	 * loop and once after it 7 over 46 (159565) each, so the value read after
	 * the loop goes to memory; with no weight for the loop the value the
	 * loop reads would cost 56679 and go instead.
	 */
	make_function(&arena, &func);
	entry = cg_block_new(&func);
	body = cg_block_new(&func);
	exit_block = cg_block_new(&func);
	heavy_first = cg_vreg_new(&func, 0);
	heavy_second = cg_vreg_new(&func, 0);
	looped = cg_vreg_new(&func, 0);
	outside = cg_vreg_new(&func, 0);
	inner = cg_vreg_new(&func, 0);
	condition = cg_vreg_new(&func, 0);
	append_li(entry, heavy_first, 1);
	append_li(entry, heavy_second, 2);
	append_li(entry, looped, 3);
	append_li(entry, outside, 4);
	for (count = 0;
	     count < 5;
	     count++)
		append_out(entry, heavy_first);

	for (count = 0;
	     count < 5;
	     count++)
		append_out(entry, heavy_second);

	inst = cg_append(entry, FAKE_BR, 1, NULL);
	inst->op[0] = cg_opd_block(1);
	append_li(body, inner, 9);
	append_out(body, inner);
	append_out(body, looped);
	append_li(body, condition, 0);
	append_branch(body, condition, 1, 2);
	append_out(exit_block, outside);
	append_out(exit_block, outside);
	append_out(exit_block, heavy_first);
	append_out(exit_block, heavy_second);
	append_return(exit_block);
	CHECK_U64(same_outputs_after_allocation(&func, 0), 1);
	CHECK_U64(spill_slot_count(&func), 1);
	CHECK_STR(block_text(entry),
		  "li r1, 1\n"
		  "li r2, 2\n"
		  "li r3, 3\n"
		  "li r5, 4\n"
		  "st [s0], r5\n"
		  "out r1\n"
		  "out r1\n"
		  "out r1\n"
		  "out r1\n"
		  "out r1\n"
		  "out r2\n"
		  "out r2\n"
		  "out r2\n"
		  "out r2\n"
		  "out r2\n"
		  "br b1\n");
	CHECK_STR(block_text(body),
		  "li r4, 9\n"
		  "out r4\n"
		  "out r3\n"
		  "li r4, 0\n"
		  "jnz r4, b1\n"
		  "br b2\n");
	CHECK_STR(block_text(exit_block),
		  "ld r5, [s0]\n"
		  "out r5\n"
		  "ld r5, [s0]\n"
		  "out r5\n"
		  "out r1\n"
		  "out r2\n"
		  "li r1, 0\n"
		  "ret\n");
	drop_function(&arena, &func);
}

/* Checks ra deterministic. */
static void
test_ra_deterministic(void)
{
	struct zc_arena arena_first;
	struct zc_arena arena_second;
	struct cg_func first;
	struct cg_func second;
	char text_first[8192];
	uint32_t block_number;
	unsigned long seed;
	int optimize;
	int same;
	const char *text;

	/* The same random function allocated twice gives the same instructions, with and without hints. */
	for (optimize = 0;
	     optimize < 2;
	     optimize++) {
		for (seed = 1;
		     seed <= 40;
		     seed++) {
			make_function(&arena_first, &first);
			make_function(&arena_second, &second);
			cg_fake_random_func(&first, seed, 60);
			cg_fake_random_func(&second, seed, 60);
			CHECK_U64(allocate(&first, optimize), 0);
			CHECK_U64(allocate(&second, optimize), 0);
			CHECK_U64(cg_block_count(&first), cg_block_count(&second));
			CHECK_U64(cg_slot_count(&first), cg_slot_count(&second));

			/* Compares the text of every block. */
			same = 1;
			for (block_number = 0;
			     block_number < cg_block_count(&first);
			     block_number++) {
				text = block_text(cg_block_at(&first, block_number));
				strncpy(text_first, text, sizeof(text_first) - 1);
				text_first[sizeof(text_first) - 1] = '\0';
				text = block_text(cg_block_at(&second, block_number));
				if (strcmp(text_first, text) != 0)
					same = 0;
			}

			CHECK_U64(same, 1);
			drop_function(&arena_first, &first);
			drop_function(&arena_second, &second);
		}
	}
}

/* Checks ra random equivalence. */
static void
test_ra_random_equivalence(void)
{
	struct zc_arena arena;
	struct cg_func func;
	int64_t args[2];
	unsigned count_before;
	unsigned count_after;
	unsigned count_frame;
	unsigned long seed;
	unsigned spilled_functions;
	unsigned unspilled_functions;
	int optimize;
	int status_before;
	int status_after;
	int status_frame;
	int verified;
	int status;
	struct zc_diag diag;

	/* Random functions of up to six blocks and forty registers give the same outputs before allocation, after it, and after the frame is laid out and the callee-saved registers are saved. */
	zc_diag_init(&diag, "test_cg_ra", stderr);
	spilled_functions = 0;
	unspilled_functions = 0;
	for (optimize = 0;
	     optimize < 2;
	     optimize++) {
		for (seed = 1;
		     seed <= 2000;
		     seed++) {
			make_function(&arena, &func);
			cg_fake_random_func(&func, seed, 20 + (unsigned)(seed % 60));
			verified = cg_verify(&func, &cg_fake_ops, 0, &diag);
			CHECK_I64(verified, 0);
			args[0] = (int64_t)(seed * 3 + 1);
			args[1] = -(int64_t)seed;
			count_before = 0;
			count_after = 0;
			count_frame = 0;
			status_before = cg_fake_run(&func, args, 2, outputs_before, &count_before, RUN_OUTPUT_LIMIT);

			/* Allocates. */
			status = allocate(&func, optimize);
			CHECK_I64(status, 0);
			CHECK_U64(virtual_operand_count(&func), 0);
			verified = cg_verify(&func, &cg_fake_ops, 0, &diag);
			CHECK_I64(verified, 0);
			status_after = cg_fake_run(&func, args, 2, outputs_after, &count_after, RUN_OUTPUT_LIMIT);
			CHECK_I64(status_before, 0);
			CHECK_I64(status_after, 0);
			CHECK_U64(count_before, count_after);
			if (count_before == count_after)
				CHECK_MEM(outputs_before, outputs_after, count_before * sizeof(int64_t));

			if (spill_slot_count(&func) > 0)
				spilled_functions++;
			else
				unspilled_functions++;

			/* Lays out the frame and runs once more; the saved registers and the resolved slots must not change the outputs. */
			cg_fake_ops.finish_frame(&func);
			verified = cg_verify(&func, &cg_fake_ops, 1, &diag);
			CHECK_I64(verified, 0);
			status_frame = cg_fake_run(&func, args, 2, outputs_after, &count_frame, RUN_OUTPUT_LIMIT);
			CHECK_I64(status_frame, 0);
			CHECK_U64(count_before, count_frame);
			if (count_before == count_frame)
				CHECK_MEM(outputs_before, outputs_after, count_before * sizeof(int64_t));

			drop_function(&arena, &func);
		}
	}

	/* The generator must have produced both kinds of function: the runs would prove little if none was spilled, or if all were. */
	CHECK(spilled_functions > 500);
	CHECK(unspilled_functions > 10);
}

/* Checks three-register memory spill rewriting with two allocatable registers. */
static void
test_ra_three_use_address(void)
{
	static const cg_reg two_allocatable[] = { 1, 2, CG_REG_NONE };
	static const cg_reg two_scratch[] = { 5, 6, CG_REG_NONE };
	static const struct cg_reg_class two_classes[1] = {
		{ "gpr", 8, two_allocatable, two_scratch, 0 }
	};
	struct cg_target_ops addr_ops;
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst *inst;
	struct zc_diag diag;
	cg_reg base;
	cg_reg idx;
	cg_reg val;
	cg_reg check;
	int64_t args[2];
	unsigned count_before;
	unsigned count_after;
	unsigned count_frame;
	int status;

	addr_ops = cg_fake_ops;
	addr_ops.classes = two_classes;
	addr_ops.address_code = cg_fake_address_code;
	args[0] = 0;
	args[1] = 0;
	zc_diag_init(&diag, "three_use", stderr);

	/* 1. All three spilled across a call: base, index, and stored value. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	base = cg_vreg_new(&func, 0);
	idx = cg_vreg_new(&func, 0);
	val = cg_vreg_new(&func, 0);
	check = cg_vreg_new(&func, 0);
	append_li(block, base, 8000);
	append_li(block, idx, 10);
	append_li(block, val, 12345);
	append_call(block);
	inst = cg_append(block, FAKE_ST, 2, NULL);
	inst->op[0] = cg_opd_mem(base, idx, 4, 8, 8);
	inst->op[1] = cg_opd_reg(val, 8);
	inst = cg_append(block, FAKE_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(check, 8);
	inst->op[1] = cg_opd_mem(base, idx, 4, 8, 8);
	append_out(block, check);
	append_return(block);
	CHECK_I64(cg_verify(&func, &addr_ops, 0, &diag), 0);
	CHECK_I64(cg_fake_run(&func, args, 2, outputs_before, &count_before, RUN_OUTPUT_LIMIT), 0);
	status = allocate_with(&func, &addr_ops, 0);
	CHECK_I64(status, 0);
	CHECK(spill_slot_count(&func) >= 3);
	CHECK_I64(cg_verify(&func, &addr_ops, 0, &diag), 0);
	CHECK_I64(cg_fake_run(&func, args, 2, outputs_after, &count_after, RUN_OUTPUT_LIMIT), 0);
	CHECK_U64(count_before, count_after);
	CHECK_I64(outputs_after[0], 12345);
	addr_ops.finish_frame(&func);
	CHECK_I64(cg_verify(&func, &addr_ops, 1, &diag), 0);
	CHECK_I64(cg_fake_run(&func, args, 2, outputs_after, &count_frame, RUN_OUTPUT_LIMIT), 0);
	CHECK_U64(count_before, count_frame);
	CHECK_I64(outputs_after[0], 12345);
	drop_function(&arena, &func);

	/* 2. Two spilled, one in a physical register: base and index spilled, value in r1. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	base = cg_vreg_new(&func, 0);
	idx = cg_vreg_new(&func, 0);
	check = cg_vreg_new(&func, 0);
	append_li(block, base, 9000);
	append_li(block, idx, 5);
	append_call(block);
	append_li(block, 1, 777);
	inst = cg_append(block, FAKE_ST, 2, NULL);
	inst->op[0] = cg_opd_mem(base, idx, 8, 16, 8);
	inst->op[1] = cg_opd_reg(1, 8);
	inst = cg_append(block, FAKE_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(check, 8);
	inst->op[1] = cg_opd_mem(base, idx, 8, 16, 8);
	append_out(block, check);
	append_return(block);
	CHECK_I64(cg_verify(&func, &addr_ops, 0, &diag), 0);
	CHECK_I64(cg_fake_run(&func, args, 2, outputs_before, &count_before, RUN_OUTPUT_LIMIT), 0);
	CHECK_I64(allocate_with(&func, &addr_ops, 0), 0);
	CHECK_I64(cg_fake_run(&func, args, 2, outputs_after, &count_after, RUN_OUTPUT_LIMIT), 0);
	CHECK_U64(count_before, count_after);
	CHECK_I64(outputs_after[0], 777);
	drop_function(&arena, &func);

	/* 3. Index equals base, both spilled alongside spilled value. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	base = cg_vreg_new(&func, 0);
	val = cg_vreg_new(&func, 0);
	check = cg_vreg_new(&func, 0);
	append_li(block, base, 1000);
	append_li(block, val, 4242);
	append_call(block);
	inst = cg_append(block, FAKE_ST, 2, NULL);
	inst->op[0] = cg_opd_mem(base, base, 4, 8, 8);
	inst->op[1] = cg_opd_reg(val, 8);
	inst = cg_append(block, FAKE_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(check, 8);
	inst->op[1] = cg_opd_mem(base, base, 4, 8, 8);
	append_out(block, check);
	append_return(block);
	CHECK_I64(cg_verify(&func, &addr_ops, 0, &diag), 0);
	CHECK_I64(cg_fake_run(&func, args, 2, outputs_before, &count_before, RUN_OUTPUT_LIMIT), 0);
	CHECK_I64(allocate_with(&func, &addr_ops, 0), 0);
	CHECK_I64(cg_fake_run(&func, args, 2, outputs_after, &count_after, RUN_OUTPUT_LIMIT), 0);
	CHECK_U64(count_before, count_after);
	CHECK_I64(outputs_after[0], 4242);
	drop_function(&arena, &func);

	/* 4. Value equals index, both spilled alongside spilled base. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	base = cg_vreg_new(&func, 0);
	idx = cg_vreg_new(&func, 0);
	check = cg_vreg_new(&func, 0);
	append_li(block, base, 12000);
	append_li(block, idx, 16);
	append_call(block);
	inst = cg_append(block, FAKE_ST, 2, NULL);
	inst->op[0] = cg_opd_mem(base, idx, 4, 8, 8);
	inst->op[1] = cg_opd_reg(idx, 8);
	inst = cg_append(block, FAKE_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(check, 8);
	inst->op[1] = cg_opd_mem(base, idx, 4, 8, 8);
	append_out(block, check);
	append_return(block);
	CHECK_I64(cg_verify(&func, &addr_ops, 0, &diag), 0);
	CHECK_I64(cg_fake_run(&func, args, 2, outputs_before, &count_before, RUN_OUTPUT_LIMIT), 0);
	CHECK_I64(allocate_with(&func, &addr_ops, 0), 0);
	CHECK_I64(cg_fake_run(&func, args, 2, outputs_after, &count_after, RUN_OUTPUT_LIMIT), 0);
	CHECK_U64(count_before, count_after);
	CHECK_I64(outputs_after[0], 16);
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
	test_ra_no_pressure();
	test_ra_pressure_spill();
	test_ra_call_crossing();
	test_ra_fixed_conflict();
	test_ra_hint();
	test_ra_tied_spill();
	test_ra_spill_three_address();
	test_ra_scratch_limit();
	test_ra_spill_before_first_terminator();
	test_ra_identity_copy_only_is_copy();
	test_ra_callee_saved_recorded();
	test_ra_holes();
	test_ra_loop_weight();
	test_ra_deterministic();
	test_ra_random_equivalence();
	test_ra_three_use_address();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_cg_ra");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
