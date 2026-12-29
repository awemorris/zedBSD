/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the machine representation.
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
 * The text of the diagnostics a check wrote, read back from the stream it was
 * given.
 */
static char verify_message[2048];

/*
 * Machine functions of the checks below are built with the test machine's
 * instructions; these helpers keep each case short.
 */
static void
make_function(
	struct zc_arena *arena,
	struct cg_func *func)
{
	/* Starts an empty function named f. */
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

/* Appends an instruction with a register and an immediate operand. */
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

/* Appends an instruction with one register operand: out reg. */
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

/* Appends a branch to a block. */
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

/* Appends jnz reg, target. */
static void
append_jnz(
	struct cg_block *block,
	cg_reg reg,
	uint32_t target)
{
	struct cg_inst *inst;

	/* jnz reg, target */
	inst = cg_append(block, FAKE_JNZ, 2, NULL);
	inst->op[0] = cg_opd_reg(reg, 8);
	inst->op[1] = cg_opd_block(target);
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

/* Returns successor number position of a block, or 0xffffffff when it has fewer. */
static uint32_t
successor_at(
	const struct cg_block *block,
	size_t position)
{
	const uint32_t *entry;

	/* A position past the list has no successor. */
	if (position >= block->succs.count)
		return 0xffffffffU;

	/* The block number at that position. */
	entry = zc_vec_at(&block->succs, position);
	return *entry;
}

/*
 * Runs cg_verify and reads back what it wrote.
 */
static int
run_verify(
	const struct cg_func *func,
	const struct cg_target_ops *ops,
	int allocated,
	unsigned long *error_count)
{
	struct zc_diag diag;
	FILE *stream;
	size_t length;
	int status;

	/* Gives the check a stream of its own to write its messages to. */
	stream = tmpfile();
	zc_diag_init(&diag, "verify", stream);

	/* Runs the check. */
	status = cg_verify(func, ops, allocated, &diag);

	/* Reads the messages back. */
	rewind(stream);
	length = fread(verify_message, 1, sizeof(verify_message) - 1, stream);
	verify_message[length] = '\0';
	fclose(stream);
	*error_count = diag.error_count;

	/* Succeeded: the status of the check. */
	return status;
}

/*
 * Machine descriptions that differ from the test machine in one respect each,
 * so the rules about fixed registers, ties and terminators have something to
 * break.  They start as copies of the test machine's.
 */
static struct cg_target_ops fixed_ops;
static struct cg_target_ops defining_ops;

/* A register of fixed number: the operand of the output instruction must be register 2. */
static void
fixed_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	/* Takes the test machine's answer and fixes the output instruction's register. */
	cg_fake_ops.operand_info(inst, info);
	if (inst->opcode == FAKE_OUT)
		info->fixed[0] = 2;
}

/* Registers a terminator defines: a branch that writes register 1, a jump whose register operand is written. */
static void
defining_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	static const cg_reg written[] = { 1, CG_REG_NONE };

	/* Takes the test machine's answer and makes terminators write. */
	cg_fake_ops.operand_info(inst, info);
	if (inst->opcode == FAKE_BR)
		info->implicit_defs = written;

	if (inst->opcode == FAKE_JNZ)
		info->flags[0] = CG_DEF;
}

/* Checks func init free. */
static void
test_func_init_free(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *first;
	struct cg_block *second;

	/* A new function is empty and keeps its name and arena. */
	make_function(&arena, &func);
	CHECK_STR(func.name, "f");
	CHECK(func.arena == &arena);
	CHECK_U64(cg_block_count(&func), 0);
	CHECK_U64(cg_slot_count(&func), 0);
	CHECK_U64(func.vreg_count, 0);
	CHECK_U64(func.used_callee_saved, 0);
	CHECK_U64(func.has_calls, 0);

	/* Blocks are numbered in the order they are made, and each starts empty. */
	first = cg_block_new(&func);
	second = cg_block_new(&func);
	CHECK_U64(first->index, 0);
	CHECK_U64(second->index, 1);
	CHECK(cg_block_at(&func, 0) == first);
	CHECK(cg_block_at(&func, 1) == second);
	CHECK_U64(cg_block_count(&func), 2);
	CHECK_U64(cg_inst_count(first), 0);
	CHECK_U64(first->succs.count, 0);

	/* A slot has the size and alignment it was made with, no place yet and is not a spill slot. */
	CHECK_U64(cg_slot_new(&func, 24, 8), 0);
	CHECK_U64(cg_slot_new(&func, 4, 4), 1);
	CHECK_U64(cg_slot_count(&func), 2);
	CHECK_U64(cg_slot_at(&func, 0)->size, 24);
	CHECK_U64(cg_slot_at(&func, 0)->align, 8);
	CHECK_U64(cg_slot_at(&func, 1)->size, 4);
	CHECK_I64(cg_slot_at(&func, 1)->offset, 0);
	CHECK_U64(cg_slot_at(&func, 1)->is_spill, 0);

	/* Freeing empties the function. */
	cg_vreg_new(&func, 0);
	drop_function(&arena, &func);
	CHECK_U64(cg_block_count(&func), 0);
	CHECK_U64(cg_slot_count(&func), 0);
	CHECK_U64(func.vreg_count, 0);
}

/* Checks vreg class. */
static void
test_vreg_class(void)
{
	struct zc_arena arena;
	struct cg_func func;
	cg_reg first;
	cg_reg second;
	cg_reg third;

	/* Virtual registers are numbered from the base, each with the class it was made with. */
	make_function(&arena, &func);
	first = cg_vreg_new(&func, 0);
	second = cg_vreg_new(&func, 1);
	third = cg_vreg_new(&func, 0);
	CHECK_U64(first, CG_VREG_BASE);
	CHECK_U64(second, CG_VREG_BASE + 1);
	CHECK_U64(third, CG_VREG_BASE + 2);
	CHECK_U64(func.vreg_count, 3);
	CHECK_U64(cg_vreg_class(&func, first), 0);
	CHECK_U64(cg_vreg_class(&func, second), 1);
	CHECK_U64(cg_vreg_class(&func, third), 0);

	/* Numbers below the base are physical, from the base on virtual. */
	CHECK_U64(cg_reg_is_virtual(CG_REG_NONE), 0);
	CHECK_U64(cg_reg_is_virtual(1), 0);
	CHECK_U64(cg_reg_is_virtual(CG_VREG_BASE - 1), 0);
	CHECK_U64(cg_reg_is_virtual(CG_VREG_BASE), 1);
	CHECK_U64(cg_reg_is_virtual(CG_VREG_BASE + 1000), 1);
	drop_function(&arena, &func);
}

/* Checks append insert. */
static void
test_append_insert(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst *inst;
	struct zc_loc loc;
	unsigned number;
	unsigned position;

	/* An appended instruction goes last, keeps its opcode, operand count and position, and has empty operands. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	loc.file = "x.c";
	loc.line = 7;
	loc.column = 3;
	inst = cg_append(block, 11, 2, &loc);
	CHECK_U64(inst->opcode, 11);
	CHECK_U64(inst->operand_count, 2);
	CHECK_U64(inst->op[0].kind, CG_OPD_NONE);
	CHECK_U64(inst->op[1].kind, CG_OPD_NONE);
	CHECK_U64(inst->loc.line, 7);
	CHECK_U64(inst->loc.column, 3);
	CHECK_STR(inst->loc.file, "x.c");
	inst = cg_append(block, 12, 0, NULL);
	CHECK_U64(inst->loc.line, 0);
	CHECK_U64(cg_inst_count(block), 2);

	/* An insertion goes before the position given, at the front, in the middle and at the end. */
	cg_insert(block, 0, 10, 1, NULL);
	cg_insert(block, 2, 20, 3, &loc);
	cg_insert(block, 4, 30, 0, NULL);
	CHECK_U64(cg_inst_count(block), 5);
	CHECK_U64(cg_inst_at(block, 0)->opcode, 10);
	CHECK_U64(cg_inst_at(block, 1)->opcode, 11);
	CHECK_U64(cg_inst_at(block, 2)->opcode, 20);
	CHECK_U64(cg_inst_at(block, 3)->opcode, 12);
	CHECK_U64(cg_inst_at(block, 4)->opcode, 30);
	CHECK_U64(cg_inst_at(block, 0)->operand_count, 1);
	CHECK_U64(cg_inst_at(block, 2)->operand_count, 3);
	CHECK_U64(cg_inst_at(block, 2)->loc.line, 7);
	CHECK_U64(cg_inst_at(block, 1)->loc.line, 7);
	CHECK_U64(cg_inst_at(block, 3)->loc.line, 0);

	/* Many insertions at the front keep their order while the list grows. */
	for (number = 0;
	     number < 100;
	     number++)
		cg_insert(block, 0, 100 + number, 0, NULL);

	CHECK_U64(cg_inst_count(block), 105);
	for (position = 0;
	     position < 100;
	     position++)
		CHECK_U64(cg_inst_at(block, position)->opcode, 199 - position);

	CHECK_U64(cg_inst_at(block, 100)->opcode, 10);
	CHECK_U64(cg_inst_at(block, 104)->opcode, 30);
	drop_function(&arena, &func);
}

/* Checks operand ctors. */
static void
test_operand_ctors(void)
{
	struct cg_operand operand;

	/* An empty operand has no kind. */
	operand = cg_opd_none();
	CHECK_U64(operand.kind, CG_OPD_NONE);

	/* A register operand has the register and the size. */
	operand = cg_opd_reg(CG_VREG_BASE + 3, 4);
	CHECK_U64(operand.kind, CG_OPD_REG);
	CHECK_U64(operand.u.reg, CG_VREG_BASE + 3);
	CHECK_U64(operand.size, 4);

	/* An immediate holds a signed value. */
	operand = cg_opd_imm(-5, 8);
	CHECK_U64(operand.kind, CG_OPD_IMM);
	CHECK_I64(operand.u.imm, -5);
	CHECK_U64(operand.size, 8);

	/* A memory operand names registers, a scale and a displacement and no slot or symbol. */
	operand = cg_opd_mem(3, 4, 8, -16, 8);
	CHECK_U64(operand.kind, CG_OPD_MEM);
	CHECK_U64(operand.u.mem.base, 3);
	CHECK_U64(operand.u.mem.index, 4);
	CHECK_U64(operand.u.mem.scale, 8);
	CHECK_I64(operand.u.mem.disp, -16);
	CHECK_I64(operand.u.mem.slot, -1);
	CHECK_U64(operand.u.mem.symbol, 0);
	CHECK_U64(operand.size, 8);

	/* A slot operand names the slot and no register. */
	operand = cg_opd_slot(2, 12, 4);
	CHECK_U64(operand.kind, CG_OPD_MEM);
	CHECK_U64(operand.u.mem.base, CG_REG_NONE);
	CHECK_U64(operand.u.mem.index, CG_REG_NONE);
	CHECK_U64(operand.u.mem.scale, 1);
	CHECK_I64(operand.u.mem.disp, 12);
	CHECK_I64(operand.u.mem.slot, 2);
	CHECK_U64(operand.u.mem.symbol, 0);
	CHECK_U64(operand.size, 4);

	/* A symbol memory operand names the symbol, the displacement and the way it is reached. */
	operand = cg_opd_symmem(5, 8, CG_REF_GOT, 8);
	CHECK_U64(operand.kind, CG_OPD_MEM);
	CHECK_U64(operand.u.mem.symbol, 5);
	CHECK_I64(operand.u.mem.disp, 8);
	CHECK_U64(operand.u.mem.ref, CG_REF_GOT);
	CHECK_I64(operand.u.mem.slot, -1);
	CHECK_U64(operand.u.mem.base, CG_REG_NONE);

	/* A symbol operand names the symbol, an addend and the way it is reached. */
	operand = cg_opd_sym(9, -4, CG_REF_CALL);
	CHECK_U64(operand.kind, CG_OPD_SYM);
	CHECK_U64(operand.u.sym.symbol, 9);
	CHECK_I64(operand.u.sym.addend, -4);
	CHECK_U64(operand.u.sym.ref, CG_REF_CALL);

	/* A block operand names a block. */
	operand = cg_opd_block(6);
	CHECK_U64(operand.kind, CG_OPD_BLOCK);
	CHECK_U64(operand.u.block, 6);
}

/* Checks compute cfg. */
static void
test_compute_cfg(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	cg_reg value;
	unsigned number;

	/* A diamond with a loop: 0 branches to 1 and 2, 1 and 2 go to 3, 3 returns or loops back to 0. */
	make_function(&arena, &func);
	value = cg_vreg_new(&func, 0);
	for (number = 0;
	     number < 4;
	     number++)
		cg_block_new(&func);

	block = cg_block_at(&func, 0);
	append_li(block, value, 1);
	append_cbr(block, value, 1, 2);
	block = cg_block_at(&func, 1);
	append_br(block, 3);
	block = cg_block_at(&func, 2);
	append_br(block, 3);
	block = cg_block_at(&func, 3);
	append_jnz(block, value, 0);
	append_return(block);

	/* Computing twice gives the same lists: the old ones are cleared first. */
	cg_func_compute_cfg(&func, &cg_fake_ops);
	cg_func_compute_cfg(&func, &cg_fake_ops);
	CHECK_U64(cg_block_at(&func, 0)->succs.count, 2);
	CHECK_U64(successor_at(cg_block_at(&func, 0), 0), 1);
	CHECK_U64(successor_at(cg_block_at(&func, 0), 1), 2);
	CHECK_U64(cg_block_at(&func, 1)->succs.count, 1);
	CHECK_U64(successor_at(cg_block_at(&func, 1), 0), 3);
	CHECK_U64(cg_block_at(&func, 2)->succs.count, 1);
	CHECK_U64(successor_at(cg_block_at(&func, 2), 0), 3);

	/* The last block's jump reaches block 0 and its return reaches nothing. */
	CHECK_U64(cg_block_at(&func, 3)->succs.count, 1);
	CHECK_U64(successor_at(cg_block_at(&func, 3), 0), 0);
	drop_function(&arena, &func);
}

/* Checks compute cfg two terminators. */
static void
test_compute_cfg_two_terminators(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	cg_reg value;
	unsigned number;

	/* A conditional jump followed by a jump reaches both targets, in that order. */
	make_function(&arena, &func);
	value = cg_vreg_new(&func, 0);
	for (number = 0;
	     number < 4;
	     number++)
		cg_block_new(&func);

	block = cg_block_at(&func, 0);
	append_li(block, value, 1);
	append_jnz(block, value, 1);
	append_br(block, 2);

	/* Two terminators that name the same block reach it once. */
	block = cg_block_at(&func, 1);
	append_jnz(block, value, 3);
	append_br(block, 3);
	block = cg_block_at(&func, 2);
	append_return(block);
	block = cg_block_at(&func, 3);
	append_return(block);
	cg_func_compute_cfg(&func, &cg_fake_ops);
	CHECK_U64(cg_block_at(&func, 0)->succs.count, 2);
	CHECK_U64(successor_at(cg_block_at(&func, 0), 0), 1);
	CHECK_U64(successor_at(cg_block_at(&func, 0), 1), 2);
	CHECK_U64(cg_block_at(&func, 1)->succs.count, 1);
	CHECK_U64(successor_at(cg_block_at(&func, 1), 0), 3);

	/* A conditional branch that names one block twice reaches it once, and the order of two different targets follows the instruction. */
	cg_inst_at(cg_block_at(&func, 2), 1)->opcode = FAKE_CBR;
	cg_inst_at(cg_block_at(&func, 2), 1)->operand_count = 3;
	cg_inst_at(cg_block_at(&func, 2), 1)->op[0] = cg_opd_reg(value, 8);
	cg_inst_at(cg_block_at(&func, 2), 1)->op[1] = cg_opd_block(3);
	cg_inst_at(cg_block_at(&func, 2), 1)->op[2] = cg_opd_block(3);
	cg_func_compute_cfg(&func, &cg_fake_ops);
	CHECK_U64(cg_block_at(&func, 2)->succs.count, 1);
	CHECK_U64(successor_at(cg_block_at(&func, 2), 0), 3);
	cg_inst_at(cg_block_at(&func, 2), 1)->op[2] = cg_opd_block(0);
	cg_func_compute_cfg(&func, &cg_fake_ops);
	CHECK_U64(cg_block_at(&func, 2)->succs.count, 2);
	CHECK_U64(successor_at(cg_block_at(&func, 2), 0), 3);
	CHECK_U64(successor_at(cg_block_at(&func, 2), 1), 0);
	drop_function(&arena, &func);
}

/* Checks verify rules. */
static void
test_verify_rules(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst *inst;
	struct cg_target_ops addr_ops;
	cg_reg first;
	cg_reg second;
	cg_reg third;
	unsigned long errors;
	int status;

	/* The two machine descriptions with one respect each that differs from the test machine. */
	fixed_ops = cg_fake_ops;
	fixed_ops.operand_info = fixed_operand_info;
	defining_ops = cg_fake_ops;
	defining_ops.operand_info = defining_operand_info;

	/* A well formed function passes with no message, before and after allocation. */
	make_function(&arena, &func);
	first = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_li(block, first, 1);
	append_out(block, first);
	append_return(block);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, 0);
	CHECK_U64(errors, 0);
	CHECK_STR(verify_message, "");

	/* A virtual register left after allocation is a fault of the allocated form (M8). */
	status = run_verify(&func, &cg_fake_ops, 1, &errors);
	CHECK_I64(status, -1);
	CHECK(errors > 0);
	CHECK(strstr(verify_message, "virtual register after allocation") != NULL);
	drop_function(&arena, &func);

	/* M1: an instruction after a terminator, a block that does not end in a terminator, and an empty block. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	append_return(block);
	append_li(block, 1, 5);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "after a terminator") != NULL);
	drop_function(&arena, &func);

	make_function(&arena, &func);
	block = cg_block_new(&func);
	append_li(block, 1, 5);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "does not end in a terminator") != NULL);
	drop_function(&arena, &func);

	make_function(&arena, &func);
	cg_block_new(&func);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "no instruction") != NULL);
	drop_function(&arena, &func);

	/* M2: register 254 is a physical register; 255, 0 and a virtual register that was not made are not registers. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	append_out(block, 254);
	append_return(block);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, 0);
	drop_function(&arena, &func);

	make_function(&arena, &func);
	block = cg_block_new(&func);
	append_out(block, 255);
	append_return(block);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "does not exist") != NULL);
	drop_function(&arena, &func);

	make_function(&arena, &func);
	block = cg_block_new(&func);
	append_out(block, CG_REG_NONE);
	append_return(block);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	drop_function(&arena, &func);

	make_function(&arena, &func);
	cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_out(block, CG_VREG_BASE + 1);
	append_return(block);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	drop_function(&arena, &func);

	/* M2: a virtual register of a class the target does not have. */
	make_function(&arena, &func);
	first = cg_vreg_new(&func, 5);
	block = cg_block_new(&func);
	append_li(block, first, 1);
	append_return(block);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "class") != NULL);
	drop_function(&arena, &func);

	/* M3: a branch to a block that does not exist. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	append_br(block, 1);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "block that does not exist") != NULL);
	drop_function(&arena, &func);

	make_function(&arena, &func);
	block = cg_block_new(&func);
	append_br(block, 0);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, 0);
	drop_function(&arena, &func);

	/* M4: a slot that does not exist, and a scale that is not 1, 2, 4 or 8. */
	make_function(&arena, &func);
	first = cg_vreg_new(&func, 0);
	cg_slot_new(&func, 8, 8);
	block = cg_block_new(&func);
	inst = cg_append(block, FAKE_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(first, 8);
	inst->op[1] = cg_opd_slot(0, 0, 8);
	append_return(block);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, 0);
	inst->op[1] = cg_opd_slot(1, 0, 8);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "frame slot that does not exist") != NULL);
	inst->op[1] = cg_opd_mem(3, CG_REG_NONE, 8, 0, 8);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, 0);
	inst->op[1] = cg_opd_mem(3, CG_REG_NONE, 3, 0, 8);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "scale") != NULL);
	drop_function(&arena, &func);

	/* M5: a symbol operand that names no symbol. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	inst = cg_append(block, FAKE_CALL, 1, NULL);
	inst->op[0] = cg_opd_sym(1, 0, CG_REF_CALL);
	append_return(block);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, 0);
	inst->op[0] = cg_opd_sym(0, 0, CG_REF_CALL);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "no symbol") != NULL);
	drop_function(&arena, &func);

	/* M6: an operand the instruction needs in a certain register must hold it. */
	make_function(&arena, &func);
	first = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_li(block, 2, 1);
	append_out(block, 2);
	append_return(block);
	status = run_verify(&func, &fixed_ops, 0, &errors);
	CHECK_I64(status, 0);
	cg_inst_at(block, 1)->op[0] = cg_opd_reg(1, 8);
	status = run_verify(&func, &fixed_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "fixed register") != NULL);
	cg_inst_at(block, 1)->op[0] = cg_opd_reg(first, 8);
	status = run_verify(&func, &fixed_ops, 0, &errors);
	CHECK_I64(status, -1);
	drop_function(&arena, &func);

	/* Tied operands must name one register. */
	make_function(&arena, &func);
	first = cg_vreg_new(&func, 0);
	second = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_li(block, first, 1);
	append_li(block, second, 2);
	inst = cg_append(block, FAKE_ADDT, 3, NULL);
	inst->op[0] = cg_opd_reg(first, 8);
	inst->op[1] = cg_opd_reg(first, 8);
	inst->op[2] = cg_opd_reg(second, 8);
	append_return(block);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, 0);
	inst->op[1] = cg_opd_reg(second, 8);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "tied") != NULL);
	drop_function(&arena, &func);

	/* M7: one instruction may read two virtual registers of a class, not three (a memory operand's base and index count). */
	make_function(&arena, &func);
	first = cg_vreg_new(&func, 0);
	second = cg_vreg_new(&func, 0);
	third = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_li(block, first, 1);
	append_li(block, second, 2);
	append_li(block, third, 3);
	inst = cg_append(block, FAKE_ST, 2, NULL);
	inst->op[0] = cg_opd_mem(first, second, 8, 0, 8);
	inst->op[1] = cg_opd_reg(1, 8);
	append_return(block);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, 0);
	inst->op[1] = cg_opd_reg(third, 8);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "more than two virtual registers") != NULL);
	addr_ops = cg_fake_ops;
	addr_ops.address_code = cg_fake_address_code;
	status = run_verify(&func, &addr_ops, 0, &errors);
	CHECK_I64(status, 0);
	inst->op[0] = cg_opd_mem(first, first, 8, 0, 8);
	inst->op[1] = cg_opd_reg(second, 8);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, 0);
	drop_function(&arena, &func);

	/* M7: a result that is only written does not count, so three registers in a three-address instruction pass. */
	make_function(&arena, &func);
	first = cg_vreg_new(&func, 0);
	second = cg_vreg_new(&func, 0);
	third = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_li(block, first, 1);
	append_li(block, second, 2);
	inst = cg_append(block, FAKE_ADD, 3, NULL);
	inst->op[0] = cg_opd_reg(third, 8);
	inst->op[1] = cg_opd_reg(first, 8);
	inst->op[2] = cg_opd_reg(second, 8);
	append_return(block);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, 0);
	drop_function(&arena, &func);

	/* M8: once the frame is laid out no slot operand and no virtual register may remain. */
	make_function(&arena, &func);
	cg_slot_new(&func, 8, 8);
	block = cg_block_new(&func);
	inst = cg_append(block, FAKE_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(2, 8);
	inst->op[1] = cg_opd_slot(0, 0, 8);
	append_return(block);
	status = run_verify(&func, &cg_fake_ops, 1, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "frame slot after the frame") != NULL);
	inst->op[1] = cg_opd_mem(7, CG_REG_NONE, 1, 0, 8);
	status = run_verify(&func, &cg_fake_ops, 1, &errors);
	CHECK_I64(status, 0);
	drop_function(&arena, &func);

	/* M9: a terminator after the first one may not read a virtual register. */
	make_function(&arena, &func);
	first = cg_vreg_new(&func, 0);
	second = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_li(block, first, 1);
	append_li(block, second, 2);
	append_jnz(block, first, 0);
	append_br(block, 0);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, 0);
	cg_inst_at(block, 3)->opcode = FAKE_CBR;
	cg_inst_at(block, 3)->operand_count = 3;
	cg_inst_at(block, 3)->op[0] = cg_opd_reg(second, 8);
	cg_inst_at(block, 3)->op[1] = cg_opd_block(0);
	cg_inst_at(block, 3)->op[2] = cg_opd_block(0);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "terminator after the first reads a virtual register") != NULL);
	cg_inst_at(block, 3)->op[0] = cg_opd_reg(1, 8);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, 0);
	drop_function(&arena, &func);

	/* M9: a terminator may not write a register, by an implicit register or by an operand. */
	make_function(&arena, &func);
	block = cg_block_new(&func);
	append_br(block, 0);
	status = run_verify(&func, &defining_ops, 0, &errors);
	CHECK_I64(status, -1);
	CHECK(strstr(verify_message, "terminator defines a register") != NULL);
	drop_function(&arena, &func);

	make_function(&arena, &func);
	first = cg_vreg_new(&func, 0);
	block = cg_block_new(&func);
	append_li(block, first, 1);
	append_jnz(block, first, 0);
	append_br(block, 0);
	status = run_verify(&func, &cg_fake_ops, 0, &errors);
	CHECK_I64(status, 0);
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
	test_func_init_free();
	test_vreg_class();
	test_append_insert();
	test_operand_ctors();
	test_compute_cfg();
	test_compute_cfg_two_terminators();
	test_verify_rules();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_cg_mir");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
