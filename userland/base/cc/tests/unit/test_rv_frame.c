/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the riscv64 frame layout and spill code.
 *
 * Every expected offset and instruction was worked out by hand from the
 * layout of the frame: s0 is the stack pointer at entry; below it come the
 * variadic register save area, the saved ra and caller's s0, the
 * callee-saved registers, the slots and the outgoing argument area, and
 * the frame is a multiple of 16 bytes.  The stack pointer stays 16-byte
 * aligned and nothing is stored below it.
 *
 * Values referenced: [RVPSABI] v1.0, "Integer Calling Convention" (stack
 * alignment, no red zone) and "Register Convention" (callee-saved
 * registers, frame pointer in s0).
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "riscv64/rv.h"

/* The alignment of the mark slot of a variadic function's register save area. */
#define MARK_ALIGN	64U

/* The packed operand of a call: integer registers used, floating registers used (shifted by 4) and stack bytes (shifted by 8). */
#define PACK(gp, fp, stack)	((int64_t)((gp) | ((fp) << 4) | ((stack) << 8)))

/* Checks that an unsigned value is the expected one, naming the line of the test that asked. */
static void
expect_u64(
	int line,
	const char *what,
	uint64_t actual,
	uint64_t expected)
{
	/* Counts the check and reports a difference with the line of the caller. */
	check_count++;
	if (actual != expected)
		check_fail_u64(__FILE__, line, what, actual, expected);
}

/* Checks that a signed value is the expected one, naming the line of the test that asked. */
static void
expect_i64(
	int line,
	const char *what,
	int64_t actual,
	int64_t expected)
{
	/* Counts the check and reports a difference with the line of the caller. */
	check_count++;
	if (actual != expected)
		check_fail_i64(__FILE__, line, what, actual, expected);
}

/* Checks the number of instructions of a block. */
static void
expect_count(
	int line,
	const struct cg_block *block,
	uint32_t count)
{
	/* The block has exactly the instructions the layout makes. */
	expect_u64(line, "instruction count", cg_inst_count(block), count);
}

/* Checks an instruction of the form op dest, source, immediate (addi). */
static void
expect_addi(
	int line,
	const struct cg_block *block,
	uint32_t index,
	cg_reg dest,
	cg_reg source,
	int64_t immediate)
{
	const struct cg_inst *inst;

	/* The instruction is an addi with a register, a register and an immediate. */
	inst = cg_inst_at(block, index);
	expect_u64(line, "opcode", inst->opcode, RV_ADDI);
	expect_u64(line, "operand count", inst->operand_count, 3);
	expect_u64(line, "dest kind", inst->op[0].kind, CG_OPD_REG);
	expect_u64(line, "source kind", inst->op[1].kind, CG_OPD_REG);
	expect_u64(line, "dest", inst->op[0].u.reg, dest);
	expect_u64(line, "source", inst->op[1].u.reg, source);
	expect_u64(line, "immediate kind", inst->op[2].kind, CG_OPD_IMM);
	expect_i64(line, "immediate", inst->op[2].u.imm, immediate);
	expect_u64(line, "dest size", inst->op[0].size, 8);
	expect_u64(line, "source size", inst->op[1].size, 8);
	expect_u64(line, "immediate size", inst->op[2].size, 8);
}

/* Checks an instruction of the form op dest, left, right. */
static void
expect_reg3(
	int line,
	const struct cg_block *block,
	uint32_t index,
	uint32_t opcode,
	cg_reg dest,
	cg_reg left,
	cg_reg right)
{
	const struct cg_inst *inst;

	/* The instruction has three register operands. */
	inst = cg_inst_at(block, index);
	expect_u64(line, "opcode", inst->opcode, opcode);
	expect_u64(line, "operand count", inst->operand_count, 3);
	expect_u64(line, "dest kind", inst->op[0].kind, CG_OPD_REG);
	expect_u64(line, "left kind", inst->op[1].kind, CG_OPD_REG);
	expect_u64(line, "right kind", inst->op[2].kind, CG_OPD_REG);
	expect_u64(line, "dest", inst->op[0].u.reg, dest);
	expect_u64(line, "left", inst->op[1].u.reg, left);
	expect_u64(line, "right", inst->op[2].u.reg, right);
	expect_u64(line, "dest size", inst->op[0].size, 8);
	expect_u64(line, "left size", inst->op[1].size, 8);
	expect_u64(line, "right size", inst->op[2].size, 8);
}

/* Checks an instruction that loads or stores a register at base + disp (a load names the register first, a store the memory first). */
static void
expect_memory(
	int line,
	const struct cg_block *block,
	uint32_t index,
	uint32_t opcode,
	cg_reg reg,
	cg_reg base,
	int64_t disp)
{
	const struct cg_inst *inst;
	const struct cg_operand *register_operand;
	const struct cg_operand *memory_operand;

	/* Finds which operand is which by the opcode. */
	inst = cg_inst_at(block, index);
	expect_u64(line, "opcode", inst->opcode, opcode);
	expect_u64(line, "operand count", inst->operand_count, 2);

	if (opcode == RV_LD || opcode == RV_FLD) {
		register_operand = &inst->op[0];
		memory_operand = &inst->op[1];
	} else {
		register_operand = &inst->op[1];
		memory_operand = &inst->op[0];
	}

	expect_u64(line, "register kind", register_operand->kind, CG_OPD_REG);
	expect_u64(line, "register", register_operand->u.reg, reg);
	expect_u64(line, "memory kind", memory_operand->kind, CG_OPD_MEM);
	expect_u64(line, "base", memory_operand->u.mem.base, base);
	expect_i64(line, "disp", memory_operand->u.mem.disp, disp);
	expect_i64(line, "slot", memory_operand->u.mem.slot, -1);
	expect_u64(line, "memory size", memory_operand->size, 8);
	expect_u64(line, "register size", register_operand->size, 8);
	expect_u64(line, "index", memory_operand->u.mem.index, CG_REG_NONE);
	expect_u64(line, "scale", memory_operand->u.mem.scale, 1);
}

/* Checks an instruction that makes a constant in a register (li, or lui with the 20-bit field). */
static void
expect_constant(
	int line,
	const struct cg_block *block,
	uint32_t index,
	uint32_t opcode,
	cg_reg dest,
	int64_t value)
{
	const struct cg_inst *inst;

	/* The instruction is a register and an immediate. */
	inst = cg_inst_at(block, index);
	expect_u64(line, "opcode", inst->opcode, opcode);
	expect_u64(line, "operand count", inst->operand_count, 2);
	expect_u64(line, "dest kind", inst->op[0].kind, CG_OPD_REG);
	expect_u64(line, "value kind", inst->op[1].kind, CG_OPD_IMM);
	expect_u64(line, "dest", inst->op[0].u.reg, dest);
	expect_i64(line, "value", inst->op[1].u.imm, value);
	expect_u64(line, "dest size", inst->op[0].size, 8);
	expect_u64(line, "value size", inst->op[1].size, 8);
}

/* Checks the four instructions that open the frame: the link pair is saved and s0 is set; returns the index after them. */
static uint32_t
expect_prologue_head(
	int line,
	const struct cg_block *block,
	uint32_t start,
	int64_t link_size)
{
	/* The frame opens down to the link pair, saves ra above the caller's s0, and points s0 at the entry stack pointer. */
	expect_addi(line, block, start, RV_SP, RV_SP, 0 - link_size);
	expect_memory(line, block, start + 1, RV_SD, RV_RA, RV_SP, 8);
	expect_memory(line, block, start + 2, RV_SD, RV_S0, RV_SP, 0);
	expect_addi(line, block, start + 3, RV_S0, RV_SP, link_size);

	return start + 4;
}

/* Checks the four instructions that close the frame and the return that follows; returns the index after the return. */
static uint32_t
expect_epilogue_tail(
	int line,
	const struct cg_block *block,
	uint32_t start,
	int64_t link_size)
{
	/* sp goes back to the link pair through s0, the pair is reloaded and dropped, and the return follows. */
	expect_addi(line, block, start, RV_SP, RV_S0, 0 - link_size);
	expect_memory(line, block, start + 1, RV_LD, RV_RA, RV_SP, 8);
	expect_memory(line, block, start + 2, RV_LD, RV_S0, RV_SP, 0);
	expect_addi(line, block, start + 3, RV_SP, RV_SP, link_size);
	expect_u64(line, "return opcode", cg_inst_at(block, start + 4)->opcode, RV_RET);

	return start + 5;
}

/* Appends a return to a block. */
static void
add_return(
	struct cg_block *block)
{
	struct cg_inst *inst;

	/* The operand is the mask of the result registers; none here. */
	inst = cg_append(block, RV_RET, 1, NULL);
	inst->op[0] = cg_opd_imm(0, 8);
}

/* Appends a conditional branch comparing a0 with a1. */
static void
add_branch(
	struct cg_block *block,
	unsigned cond,
	uint32_t target)
{
	struct cg_inst *inst;

	/* The condition, the two registers compared and the block branched to. */
	inst = cg_append(block, RV_BCC, 4, NULL);
	inst->op[0] = cg_opd_imm((int64_t)cond, 8);
	inst->op[1] = cg_opd_reg(RV_X10, 8);
	inst->op[2] = cg_opd_reg(RV_X11, 8);
	inst->op[3] = cg_opd_block(target);
}

/* Appends a jump. */
static void
add_jump(
	struct cg_block *block,
	uint32_t target)
{
	struct cg_inst *inst;

	/* The only operand is the block jumped to. */
	inst = cg_append(block, RV_J, 1, NULL);
	inst->op[0] = cg_opd_block(target);
}

/* Checks the branch and the jump that end a block. */
static void
expect_branch_and_jump(
	int line,
	const struct cg_block *block,
	unsigned cond,
	uint32_t branch_target,
	uint32_t jump_target)
{
	const struct cg_inst *branch;
	const struct cg_inst *jump;
	uint32_t count;

	/* The branch is the one before last and the jump the last. */
	count = cg_inst_count(block);
	branch = cg_inst_at(block, count - 2);
	jump = cg_inst_at(block, count - 1);
	expect_u64(line, "branch opcode", branch->opcode, RV_BCC);
	expect_i64(line, "condition", branch->op[0].u.imm, (int64_t)cond);
	expect_u64(line, "left register", branch->op[1].u.reg, RV_X10);
	expect_u64(line, "right register", branch->op[2].u.reg, RV_X11);
	expect_u64(line, "branch target", branch->op[3].u.block, branch_target);
	expect_u64(line, "jump opcode", jump->opcode, RV_J);
	expect_u64(line, "jump target", jump->op[0].u.block, jump_target);
}

/* Appends a load of a0 from a slot at a displacement. */
static void
add_slot_load(
	struct cg_block *block,
	uint32_t slot,
	int64_t disp)
{
	struct cg_inst *inst;

	/* A load of eight bytes through a slot operand. */
	inst = cg_append(block, RV_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(RV_X10, 8);
	inst->op[1] = cg_opd_slot(slot, disp, 8);
}

/* Appends the address of a slot into a1. */
static void
add_slot_address(
	struct cg_block *block,
	uint32_t slot,
	int64_t disp)
{
	struct cg_inst *inst;

	/* The address of a slot, resolved by the frame layout. */
	inst = cg_append(block, RV_SLOTADDR, 2, NULL);
	inst->op[0] = cg_opd_reg(RV_X11, 8);
	inst->op[1] = cg_opd_slot(slot, disp, 8);
}

/* Appends a call with the packed operand; direct when direct is nonzero, otherwise through a0. */
static void
add_call(
	struct cg_block *block,
	int direct,
	int64_t packed)
{
	struct cg_inst *inst;

	/* The packed operand carries the stack bytes of the arguments. */
	inst = cg_append(block, direct ? RV_CALL : RV_CALLR, 2, NULL);
	if (direct)
		inst->op[0] = cg_opd_sym(1, 0, CG_REF_CALL);
	else
		inst->op[0] = cg_opd_reg(RV_X10, 8);
	inst->op[1] = cg_opd_imm(packed, 8);
}

/* Appends the address of the space dynamic allocation hands out, into a0. */
static void
add_alloca_address(
	struct cg_block *block)
{
	struct cg_inst *inst;

	/* The address is resolved against the outgoing area by the frame layout. */
	inst = cg_append(block, RV_ALLOCA_ADDR, 1, NULL);
	inst->op[0] = cg_opd_reg(RV_X10, 8);
}

/* Checks rv frame leaf. */
static void
test_rv_frame_leaf(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_block *second;
	uint32_t next;

	/* A function with no slot, no saved register and no call: the frame is only the link pair, 16 bytes. */
	zc_arena_init(&arena, 4096);
	cg_func_init(&func, &arena, "leaf");
	block = cg_block_new(&func);
	add_return(block);

	rv_finish_frame(&func);

	/* The frame is the pair: nothing more is taken after s0 is set. */
	next = expect_prologue_head(__LINE__, block, 0, 16);
	next = expect_epilogue_tail(__LINE__, block, next, 16);
	expect_count(__LINE__, block, next);
	expect_u64(__LINE__, "instructions", next, 9);

	cg_func_free(&func);

	/* Two returns each get their own epilogue; only the first block has the prologue. */
	cg_func_init(&func, &arena, "two returns");
	block = cg_block_new(&func);
	second = cg_block_new(&func);
	add_return(block);
	add_return(second);

	rv_finish_frame(&func);

	next = expect_prologue_head(__LINE__, block, 0, 16);
	next = expect_epilogue_tail(__LINE__, block, next, 16);
	expect_count(__LINE__, block, next);
	next = expect_epilogue_tail(__LINE__, second, 0, 16);
	expect_count(__LINE__, second, next);

	cg_func_free(&func);
	zc_arena_free(&arena);
}

/* Checks rv frame slots alignment. */
static void
test_rv_frame_slots_alignment(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	uint32_t slot_a;
	uint32_t slot_b;
	uint32_t slot_c;
	uint32_t slot_d;
	uint32_t next;

	/* Slots of size and alignment 1, 8, 16 and 4. */
	zc_arena_init(&arena, 4096);
	cg_func_init(&func, &arena, "slots");
	block = cg_block_new(&func);
	slot_a = cg_slot_new(&func, 1, 1);
	slot_b = cg_slot_new(&func, 8, 8);
	slot_c = cg_slot_new(&func, 16, 16);
	slot_d = cg_slot_new(&func, 4, 4);
	add_slot_load(block, slot_a, 0);
	add_slot_load(block, slot_b, 4);
	add_slot_load(block, slot_c, 0);
	add_slot_load(block, slot_d, 0);
	add_return(block);

	rv_finish_frame(&func);

	/* Upward the larger alignment comes first: 16 at 0, 8 at 16, 4 at 24, 1 at 28; they end at 29, which rounds to 32 at the largest alignment 16. */
	/* The slots sit below the link pair (16): offsets are minus (16 + 32) plus the upward offset. */
	expect_i64(__LINE__, "slot c", cg_slot_at(&func, slot_c)->offset, -48);
	expect_i64(__LINE__, "slot b", cg_slot_at(&func, slot_b)->offset, -32);
	expect_i64(__LINE__, "slot d", cg_slot_at(&func, slot_d)->offset, -24);
	expect_i64(__LINE__, "slot a", cg_slot_at(&func, slot_a)->offset, -20);

	/* The frame is 16 + 32 = 48 bytes: after the link pair 32 more bytes are taken. */
	next = expect_prologue_head(__LINE__, block, 0, 16);
	expect_addi(__LINE__, block, next, RV_SP, RV_SP, -32);
	next++;

	/* The accesses are s0-relative: offset plus displacement. */
	expect_memory(__LINE__, block, next, RV_LD, RV_X10, RV_S0, -20);
	expect_memory(__LINE__, block, next + 1, RV_LD, RV_X10, RV_S0, -28);
	expect_memory(__LINE__, block, next + 2, RV_LD, RV_X10, RV_S0, -48);
	expect_memory(__LINE__, block, next + 3, RV_LD, RV_X10, RV_S0, -24);
	next += 4;

	next = expect_epilogue_tail(__LINE__, block, next, 16);
	expect_count(__LINE__, block, next);

	cg_func_free(&func);

	/* Slots of alignment 8 and 1: upward 8-aligned at 0 and the byte at 8, ending at 9, rounded to 16 at alignment 8; the frame is 16 + 16 = 32. */
	cg_func_init(&func, &arena, "slots8");
	block = cg_block_new(&func);
	slot_a = cg_slot_new(&func, 1, 1);
	slot_b = cg_slot_new(&func, 8, 8);
	add_return(block);

	rv_finish_frame(&func);

	expect_i64(__LINE__, "slot b 8", cg_slot_at(&func, slot_b)->offset, -32);
	expect_i64(__LINE__, "slot a 8", cg_slot_at(&func, slot_a)->offset, -24);
	next = expect_prologue_head(__LINE__, block, 0, 16);
	expect_addi(__LINE__, block, next, RV_SP, RV_SP, -16);

	cg_func_free(&func);

	/* One slot of 8 bytes: 16 + 8 = 24 is not a multiple of 16, so the frame is 32 and 16 more bytes are taken; the slot is at s0 - 24. */
	cg_func_init(&func, &arena, "slot 8");
	block = cg_block_new(&func);
	slot_a = cg_slot_new(&func, 8, 8);
	add_return(block);

	rv_finish_frame(&func);

	expect_i64(__LINE__, "slot 8 offset", cg_slot_at(&func, slot_a)->offset, -24);
	next = expect_prologue_head(__LINE__, block, 0, 16);
	expect_addi(__LINE__, block, next, RV_SP, RV_SP, -16);

	cg_func_free(&func);

	/* A slot of size zero that is not the save-area mark takes no room and is no variadic function: the pair is 16 bytes and the slot is placed at the bottom of the saved part, s0 - 16. */
	cg_func_init(&func, &arena, "empty slot");
	block = cg_block_new(&func);
	slot_a = cg_slot_new(&func, 0, 8);
	add_return(block);

	rv_finish_frame(&func);

	expect_i64(__LINE__, "empty slot offset", cg_slot_at(&func, slot_a)->offset, -16);
	next = expect_prologue_head(__LINE__, block, 0, 16);
	next = expect_epilogue_tail(__LINE__, block, next, 16);
	expect_count(__LINE__, block, next);

	cg_func_free(&func);
	zc_arena_free(&arena);
}

/* Checks rv frame callee saved gpr fpr. */
static void
test_rv_frame_callee_saved_gpr_fpr(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	uint32_t next;

	/* s1, s2, fs0 and fs11 are used: four saves of 8 bytes. */
	zc_arena_init(&arena, 4096);
	cg_func_init(&func, &arena, "saved");
	block = cg_block_new(&func);
	add_return(block);
	func.used_callee_saved = ((uint64_t)1 << RV_X9) | ((uint64_t)1 << RV_X18) | ((uint64_t)1 << RV_F8) | ((uint64_t)1 << RV_F27);

	rv_finish_frame(&func);

	/* The saved area is 16 + 32 = 48 bytes, already a multiple of 16: the frame is 48 and 32 more bytes are taken after s0. */
	next = expect_prologue_head(__LINE__, block, 0, 16);
	expect_addi(__LINE__, block, next, RV_SP, RV_SP, -32);
	next++;

	/* The saves go below the pair in register order: integer registers first with sd, then the floating ones with fsd. */
	expect_memory(__LINE__, block, next, RV_SD, RV_X9, RV_S0, -24);
	expect_memory(__LINE__, block, next + 1, RV_SD, RV_X18, RV_S0, -32);
	expect_memory(__LINE__, block, next + 2, RV_FSD, RV_F8, RV_S0, -40);
	expect_memory(__LINE__, block, next + 3, RV_FSD, RV_F27, RV_S0, -48);
	next += 4;

	/* The epilogue reloads them from the same places before sp comes back. */
	expect_memory(__LINE__, block, next, RV_LD, RV_X9, RV_S0, -24);
	expect_memory(__LINE__, block, next + 1, RV_LD, RV_X18, RV_S0, -32);
	expect_memory(__LINE__, block, next + 2, RV_FLD, RV_F8, RV_S0, -40);
	expect_memory(__LINE__, block, next + 3, RV_FLD, RV_F27, RV_S0, -48);
	next += 4;

	next = expect_epilogue_tail(__LINE__, block, next, 16);
	expect_count(__LINE__, block, next);

	cg_func_free(&func);

	/* Three saves: 16 + 24 = 40 rounds up to 48, so the frame is the same size and the sp stays 16-aligned. */
	cg_func_init(&func, &arena, "saved three");
	block = cg_block_new(&func);
	add_return(block);
	func.used_callee_saved = ((uint64_t)1 << RV_X9) | ((uint64_t)1 << RV_X18) | ((uint64_t)1 << RV_F8);

	rv_finish_frame(&func);

	next = expect_prologue_head(__LINE__, block, 0, 16);
	expect_addi(__LINE__, block, next, RV_SP, RV_SP, -32);
	expect_memory(__LINE__, block, next + 3, RV_FSD, RV_F8, RV_S0, -40);

	cg_func_free(&func);
	zc_arena_free(&arena);
}

/* Checks rv frame outgoing area. */
static void
test_rv_frame_outgoing_area(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	uint32_t next;

	/* Two calls need 32 and 48 stack bytes: the area is the larger one. */
	zc_arena_init(&arena, 4096);
	cg_func_init(&func, &arena, "outgoing");
	block = cg_block_new(&func);
	add_call(block, 1, PACK(2, 1, 48));
	add_call(block, 0, PACK(0, 0, 32));
	add_return(block);

	rv_finish_frame(&func);

	/* The frame is 16 + 48 = 64: 48 more bytes after the pair. */
	next = expect_prologue_head(__LINE__, block, 0, 16);
	expect_addi(__LINE__, block, next, RV_SP, RV_SP, -48);
	next++;

	/* The calls are left as they were. */
	expect_u64(__LINE__, "call opcode", cg_inst_at(block, next)->opcode, RV_CALL);
	expect_i64(__LINE__, "call packed", cg_inst_at(block, next)->op[1].u.imm, PACK(2, 1, 48));
	expect_u64(__LINE__, "callr opcode", cg_inst_at(block, next + 1)->opcode, RV_CALLR);
	next += 2;

	next = expect_epilogue_tail(__LINE__, block, next, 16);
	expect_count(__LINE__, block, next);

	cg_func_free(&func);
	zc_arena_free(&arena);
}

/* Checks rv frame variadic save area. */
static void
test_rv_frame_variadic_save_area(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t mark;
	uint32_t next;
	unsigned index;

	/* A variadic function stores a0 to a7 into its save-area mark. */
	zc_arena_init(&arena, 4096);
	cg_func_init(&func, &arena, "variadic");
	block = cg_block_new(&func);
	mark = cg_slot_new(&func, 0, MARK_ALIGN);
	func.target_flags |= RV_FUNC_SAVE_AREA;
	for (index = 0;
	     index < 8;
	     index++) {
		inst = cg_append(block, RV_SD, 2, NULL);
		inst->op[0] = cg_opd_slot(mark, (int64_t)index * 8, 8);
		inst->op[1] = cg_opd_reg((cg_reg)(RV_X10 + index), 8);
	}
	add_return(block);

	rv_finish_frame(&func);

	/* The save area is 64 bytes just below s0, then the pair: the pair is 80 bytes down, ra at sp + 8 which is s0 - 72. */
	next = expect_prologue_head(__LINE__, block, 0, 80);

	/* The frame is exactly 80 bytes, so nothing more is taken. The save of a(n) is at s0 - 64 + 8n. */
	for (index = 0;
	     index < 8;
	     index++)
		expect_memory(__LINE__, block, next + index, RV_SD, (cg_reg)(RV_X10 + index), RV_S0, (int64_t)index * 8 - 64);
	next += 8;

	next = expect_epilogue_tail(__LINE__, block, next, 80);
	expect_count(__LINE__, block, next);
	expect_i64(__LINE__, "mark offset", cg_slot_at(&func, mark)->offset, -64);
	expect_i64(__LINE__, "ra offset", rv_saved_ra_offset(&func), -72);

	cg_func_free(&func);

	/* A slot like the mark in a function without the save area is an empty slot: the frame is the pair alone and ra is at s0 - 8. */
	cg_func_init(&func, &arena, "mark alone");
	block = cg_block_new(&func);
	cg_slot_new(&func, 0, MARK_ALIGN);
	add_return(block);

	rv_finish_frame(&func);

	next = expect_prologue_head(__LINE__, block, 0, 16);
	next = expect_epilogue_tail(__LINE__, block, next, 16);
	expect_count(__LINE__, block, next);
	expect_i64(__LINE__, "ra offset", rv_saved_ra_offset(&func), -8);

	cg_func_free(&func);

	/* With s1 saved: 64 + 16 + 8 = 88 rounds to 96, the frame is 96 and 16 more bytes are taken; s1 is below the pair, at s0 - 88. */
	cg_func_init(&func, &arena, "variadic saved");
	block = cg_block_new(&func);
	mark = cg_slot_new(&func, 0, MARK_ALIGN);
	func.target_flags |= RV_FUNC_SAVE_AREA;
	inst = cg_append(block, RV_SD, 2, NULL);
	inst->op[0] = cg_opd_slot(mark, 0, 8);
	inst->op[1] = cg_opd_reg(RV_X10, 8);
	add_return(block);
	func.used_callee_saved = (uint64_t)1 << RV_X9;

	rv_finish_frame(&func);

	next = expect_prologue_head(__LINE__, block, 0, 80);
	expect_addi(__LINE__, block, next, RV_SP, RV_SP, -16);
	expect_memory(__LINE__, block, next + 1, RV_SD, RV_X9, RV_S0, -88);

	cg_func_free(&func);
	zc_arena_free(&arena);
}

/* Checks rv frame large. */
static void
test_rv_frame_large(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t slot;
	uint32_t next;

	/* One slot of 4992 bytes (aligned to 16): the frame is 16 + 4992 = 5008 bytes. */
	zc_arena_init(&arena, 4096);
	cg_func_init(&func, &arena, "large");
	block = cg_block_new(&func);
	slot = cg_slot_new(&func, 4992, 16);
	add_slot_load(block, slot, 0);
	add_slot_load(block, slot, 4984);
	add_slot_load(block, slot, 2960);
	add_slot_load(block, slot, 2959);
	add_slot_load(block, slot, 2900);
	add_slot_address(block, slot, 0);
	add_slot_address(block, slot, 4984);
	inst = cg_append(block, RV_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(RV_X10, 8);
	inst->op[1] = cg_opd_mem(RV_S0, CG_REG_NONE, 1, 3000, 8);
	inst = cg_append(block, RV_SD, 2, NULL);
	inst->op[0] = cg_opd_slot(slot, 16, 8);
	inst->op[1] = cg_opd_reg(RV_X10, 8);
	add_return(block);

	rv_finish_frame(&func);

	expect_i64(__LINE__, "slot offset", cg_slot_at(&func, slot)->offset, -5008);

	/* 4992 more bytes after the pair do not fit an immediate: they are made in t4 and subtracted. */
	next = expect_prologue_head(__LINE__, block, 0, 16);
	expect_constant(__LINE__, block, next, RV_LI, RV_T4, 4992);
	expect_reg3(__LINE__, block, next + 1, RV_SUB, RV_SP, RV_SP, RV_T4);
	next += 2;

	/* Offset -5008: lui takes -1 (0xFFFFF), the low 12 bits are -5008 + 4096 = -912. */
	expect_constant(__LINE__, block, next, RV_LUI, RV_T4, 0xFFFFF);
	expect_reg3(__LINE__, block, next + 1, RV_ADD, RV_T4, RV_T4, RV_S0);
	expect_memory(__LINE__, block, next + 2, RV_LD, RV_X10, RV_T4, -912);
	next += 3;

	/* Offset -24 and -2048 fit and are left alone. */
	expect_memory(__LINE__, block, next, RV_LD, RV_X10, RV_S0, -24);
	expect_memory(__LINE__, block, next + 1, RV_LD, RV_X10, RV_S0, -2048);
	next += 2;

	/* Offset -2049 does not fit: lui takes -1, the low bits are 2047. */
	expect_constant(__LINE__, block, next, RV_LUI, RV_T4, 0xFFFFF);
	expect_reg3(__LINE__, block, next + 1, RV_ADD, RV_T4, RV_T4, RV_S0);
	expect_memory(__LINE__, block, next + 2, RV_LD, RV_X10, RV_T4, 2047);
	next += 3;

	/* Offset -2108: lui takes -1, the low bits are -2108 + 4096 = 1988. */
	expect_constant(__LINE__, block, next, RV_LUI, RV_T4, 0xFFFFF);
	expect_reg3(__LINE__, block, next + 1, RV_ADD, RV_T4, RV_T4, RV_S0);
	expect_memory(__LINE__, block, next + 2, RV_LD, RV_X10, RV_T4, 1988);
	next += 3;

	/* The address of the slot at offset -5008 is built in t4 and added to s0; at -24 it is an addi. */
	expect_constant(__LINE__, block, next, RV_LI, RV_T4, -5008);
	expect_reg3(__LINE__, block, next + 1, RV_ADD, RV_X11, RV_S0, RV_T4);
	expect_addi(__LINE__, block, next + 2, RV_X11, RV_S0, -24);
	next += 3;

	/* An incoming stack argument at s0 + 3000: lui takes 1, the low bits are 3000 - 4096 = -1096. */
	expect_constant(__LINE__, block, next, RV_LUI, RV_T4, 1);
	expect_reg3(__LINE__, block, next + 1, RV_ADD, RV_T4, RV_T4, RV_S0);
	expect_memory(__LINE__, block, next + 2, RV_LD, RV_X10, RV_T4, -1096);
	next += 3;

	/* A store goes the same way (its memory operand comes first): offset -5008 + 16 = -4992 is lui -1 and low 4096 - 4992 = -896. */
	expect_constant(__LINE__, block, next, RV_LUI, RV_T4, 0xFFFFF);
	expect_reg3(__LINE__, block, next + 1, RV_ADD, RV_T4, RV_T4, RV_S0);
	expect_memory(__LINE__, block, next + 2, RV_SD, RV_X10, RV_T4, -896);
	next += 3;

	next = expect_epilogue_tail(__LINE__, block, next, 16);
	expect_count(__LINE__, block, next);

	cg_func_free(&func);
	zc_arena_free(&arena);
}

/* Checks rv frame extreme offsets. */
static void
test_rv_frame_extreme_offsets(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t next;

	/* Incoming stack arguments at the largest displacements lui and a 12-bit offset can reach together. */
	zc_arena_init(&arena, 4096);
	cg_func_init(&func, &arena, "extreme");
	block = cg_block_new(&func);

	inst = cg_append(block, RV_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(RV_X10, 8);
	inst->op[1] = cg_opd_mem(RV_S0, CG_REG_NONE, 1, 0x7FFFF000, 8);

	inst = cg_append(block, RV_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(RV_X10, 8);
	inst->op[1] = cg_opd_mem(RV_S0, CG_REG_NONE, 1, 0x7FFFF7FF, 8);

	inst = cg_append(block, RV_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(RV_X10, 8);
	inst->op[1] = cg_opd_mem(RV_S0, CG_REG_NONE, 1, -2147483647 - 1, 8);

	/* 6144 = 0x1800: the low 12 bits 0x800 are -2048, so lui takes 2. */
	inst = cg_append(block, RV_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(RV_X10, 8);
	inst->op[1] = cg_opd_mem(RV_S0, CG_REG_NONE, 1, 6144, 8);

	/* 2047 is the largest displacement an instruction holds: it stays. */
	inst = cg_append(block, RV_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(RV_X10, 8);
	inst->op[1] = cg_opd_mem(RV_S0, CG_REG_NONE, 1, 2047, 8);

	/* A displacement on another base register is the lowering's own and is left as it is. */
	inst = cg_append(block, RV_LD, 2, NULL);
	inst->op[0] = cg_opd_reg(RV_X10, 8);
	inst->op[1] = cg_opd_mem(RV_X11, CG_REG_NONE, 1, 3000, 8);

	add_return(block);

	rv_finish_frame(&func);

	/* 0x7FFFF000: lui 0x7FFFF and nothing in the low bits. */
	next = expect_prologue_head(__LINE__, block, 0, 16);
	expect_constant(__LINE__, block, next, RV_LUI, RV_T4, 0x7FFFF);
	expect_reg3(__LINE__, block, next + 1, RV_ADD, RV_T4, RV_T4, RV_S0);
	expect_memory(__LINE__, block, next + 2, RV_LD, RV_X10, RV_T4, 0);
	next += 3;

	/* 0x7FFFF7FF: lui 0x7FFFF and 2047. */
	expect_constant(__LINE__, block, next, RV_LUI, RV_T4, 0x7FFFF);
	expect_reg3(__LINE__, block, next + 1, RV_ADD, RV_T4, RV_T4, RV_S0);
	expect_memory(__LINE__, block, next + 2, RV_LD, RV_X10, RV_T4, 2047);
	next += 3;

	/* -2^31: the 20-bit field 0x80000, which lui sign-extends to -2^31, and nothing in the low bits. */
	expect_constant(__LINE__, block, next, RV_LUI, RV_T4, 0x80000);
	expect_reg3(__LINE__, block, next + 1, RV_ADD, RV_T4, RV_T4, RV_S0);
	expect_memory(__LINE__, block, next + 2, RV_LD, RV_X10, RV_T4, 0);
	next += 3;

	/* 6144: lui 2 and -2048. */
	expect_constant(__LINE__, block, next, RV_LUI, RV_T4, 2);
	expect_reg3(__LINE__, block, next + 1, RV_ADD, RV_T4, RV_T4, RV_S0);
	expect_memory(__LINE__, block, next + 2, RV_LD, RV_X10, RV_T4, -2048);
	next += 3;

	/* 2047 and the other base stay as they are. */
	expect_memory(__LINE__, block, next, RV_LD, RV_X10, RV_S0, 2047);
	expect_memory(__LINE__, block, next + 1, RV_LD, RV_X10, RV_X11, 3000);
	next += 2;

	next = expect_epilogue_tail(__LINE__, block, next, 16);
	expect_count(__LINE__, block, next);

	cg_func_free(&func);
	zc_arena_free(&arena);
}

/* Checks rv frame boundary 2064. */
static void
test_rv_frame_boundary_2064(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	uint32_t next;

	/* A slot of 2048 bytes makes the frame 16 + 2048 = 2064: 2048 more bytes after the pair is the largest addi. */
	zc_arena_init(&arena, 4096);
	cg_func_init(&func, &arena, "frame 2064");
	block = cg_block_new(&func);
	cg_slot_new(&func, 2048, 16);
	add_return(block);

	rv_finish_frame(&func);

	next = expect_prologue_head(__LINE__, block, 0, 16);
	expect_addi(__LINE__, block, next, RV_SP, RV_SP, -2048);
	next++;
	next = expect_epilogue_tail(__LINE__, block, next, 16);
	expect_count(__LINE__, block, next);

	cg_func_free(&func);

	/* A slot of 2064 bytes makes the frame 2080: 2064 more bytes need t4. */
	cg_func_init(&func, &arena, "frame 2080");
	block = cg_block_new(&func);
	cg_slot_new(&func, 2064, 16);
	add_return(block);

	rv_finish_frame(&func);

	next = expect_prologue_head(__LINE__, block, 0, 16);
	expect_constant(__LINE__, block, next, RV_LI, RV_T4, 2064);
	expect_reg3(__LINE__, block, next + 1, RV_SUB, RV_SP, RV_SP, RV_T4);
	next += 2;
	next = expect_epilogue_tail(__LINE__, block, next, 16);
	expect_count(__LINE__, block, next);

	cg_func_free(&func);
	zc_arena_free(&arena);
}

/* Checks rv frame alloca. */
static void
test_rv_frame_alloca(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	uint32_t next;

	/* A call needs 32 outgoing bytes: dynamic space starts above them, at sp + 32. */
	zc_arena_init(&arena, 4096);
	cg_func_init(&func, &arena, "alloca");
	block = cg_block_new(&func);
	add_call(block, 1, PACK(0, 0, 32));
	add_alloca_address(block);
	add_return(block);

	rv_finish_frame(&func);

	next = expect_prologue_head(__LINE__, block, 0, 16);
	expect_addi(__LINE__, block, next, RV_SP, RV_SP, -32);
	expect_addi(__LINE__, block, next + 2, RV_X10, RV_SP, 32);

	cg_func_free(&func);

	/* With no call the space starts at sp. */
	cg_func_init(&func, &arena, "alloca no call");
	block = cg_block_new(&func);
	add_alloca_address(block);
	add_return(block);

	rv_finish_frame(&func);

	next = expect_prologue_head(__LINE__, block, 0, 16);
	expect_addi(__LINE__, block, next, RV_X10, RV_SP, 0);

	cg_func_free(&func);

	/* An outgoing area of 2064 bytes does not fit an immediate: it goes through t4. */
	cg_func_init(&func, &arena, "alloca large area");
	block = cg_block_new(&func);
	add_call(block, 1, PACK(0, 0, 2064));
	add_alloca_address(block);
	add_return(block);

	rv_finish_frame(&func);

	/* The frame is 16 + 2064 = 2080, taken through t4 as well, so the alloca address follows at index 6. */
	next = expect_prologue_head(__LINE__, block, 0, 16);
	expect_constant(__LINE__, block, next, RV_LI, RV_T4, 2064);
	expect_reg3(__LINE__, block, next + 1, RV_SUB, RV_SP, RV_SP, RV_T4);
	expect_u64(__LINE__, "call", cg_inst_at(block, next + 2)->opcode, RV_CALL);
	expect_constant(__LINE__, block, next + 3, RV_LI, RV_T4, 2064);
	expect_reg3(__LINE__, block, next + 4, RV_ADD, RV_X10, RV_SP, RV_T4);

	cg_func_free(&func);
	zc_arena_free(&arena);
}

/* Checks rv spill code gpr fpr. */
static void
test_rv_spill_code_gpr_fpr(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct zc_vec insts;
	const struct cg_inst *inst;

	zc_arena_init(&arena, 4096);
	cg_func_init(&func, &arena, "spill");
	zc_vec_init(&insts, sizeof(struct cg_inst));

	/* A reload of an integer register is a load of 8 bytes from the slot; the slot operand has no base yet. */
	rv_spill_code(&func, &insts, RV_X30, RV_CLASS_GPR, 3, 1);
	inst = zc_vec_at(&insts, 0);
	expect_u64(__LINE__, "ld operand count", inst->operand_count, 2);
	expect_u64(__LINE__, "ld opcode", inst->opcode, RV_LD);
	expect_u64(__LINE__, "ld register", inst->op[0].u.reg, RV_X30);
	expect_u64(__LINE__, "ld register size", inst->op[0].size, 8);
	expect_u64(__LINE__, "ld memory kind", inst->op[1].kind, CG_OPD_MEM);
	expect_i64(__LINE__, "ld slot", inst->op[1].u.mem.slot, 3);
	expect_u64(__LINE__, "ld base", inst->op[1].u.mem.base, CG_REG_NONE);
	expect_i64(__LINE__, "ld disp", inst->op[1].u.mem.disp, 0);
	expect_u64(__LINE__, "ld size", inst->op[1].size, 8);

	/* A store of an integer register is an 8-byte store, the memory operand first. */
	rv_spill_code(&func, &insts, RV_X31, RV_CLASS_GPR, 4, 0);
	inst = zc_vec_at(&insts, 1);
	expect_u64(__LINE__, "sd opcode", inst->opcode, RV_SD);
	expect_u64(__LINE__, "sd operand count", inst->operand_count, 2);
	expect_i64(__LINE__, "sd slot", inst->op[0].u.mem.slot, 4);
	expect_i64(__LINE__, "sd disp", inst->op[0].u.mem.disp, 0);
	expect_u64(__LINE__, "sd base", inst->op[0].u.mem.base, CG_REG_NONE);
	expect_u64(__LINE__, "sd register", inst->op[1].u.reg, RV_X31);
	expect_u64(__LINE__, "sd register size", inst->op[1].size, 8);
	expect_u64(__LINE__, "sd memory size", inst->op[0].size, 8);
	expect_u64(__LINE__, "sd memory kind", inst->op[0].kind, CG_OPD_MEM);

	/* A floating register is loaded and stored whole with fld and fsd. */
	rv_spill_code(&func, &insts, RV_F30, RV_CLASS_FPR, 5, 1);
	inst = zc_vec_at(&insts, 2);
	expect_u64(__LINE__, "fld opcode", inst->opcode, RV_FLD);
	expect_u64(__LINE__, "fld register", inst->op[0].u.reg, RV_F30);
	expect_i64(__LINE__, "fld slot", inst->op[1].u.mem.slot, 5);

	rv_spill_code(&func, &insts, RV_F31, RV_CLASS_FPR, 6, 0);
	inst = zc_vec_at(&insts, 3);
	expect_u64(__LINE__, "fsd opcode", inst->opcode, RV_FSD);
	expect_i64(__LINE__, "fsd slot", inst->op[0].u.mem.slot, 6);
	expect_u64(__LINE__, "fsd register", inst->op[1].u.reg, RV_F31);

	expect_u64(__LINE__, "count", insts.count, 4);

	zc_vec_free(&insts);
	cg_func_free(&func);
	zc_arena_free(&arena);
}

/* Checks that under the placement pass a branch to the following block is inverted, and that every other shape is kept. */
static void
test_rv_frame_fallthrough(void)
{
	static const unsigned conditions[6] = { RV_CC_EQ, RV_CC_NE, RV_CC_LT, RV_CC_GE, RV_CC_LTU, RV_CC_GEU };
	static const unsigned inverses[6] = { RV_CC_NE, RV_CC_EQ, RV_CC_GE, RV_CC_LT, RV_CC_GEU, RV_CC_LTU };
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *blocks[8];
	struct cg_block *block;
	const struct cg_inst *inst;
	unsigned position;
	unsigned placed;
	uint32_t count;

	/*
	 * Six blocks branch to the following one and jump to block 7, one for each condition; blocks 6 and 7 return.
	 * With the pass the branch takes the opposite condition to block 7 and the jump goes to the following block, which the writer leaves out.
	 * Without the pass nothing changes.
	 */
	for (placed = 0;
	     placed < 2;
	     placed++) {
		zc_arena_init(&arena, 4096);
		cg_func_init(&func, &arena, "branches");
		if (placed != 0)
			func.passes = IR_PASS_PLACE;

		for (position = 0;
		     position < 8;
		     position++)
			blocks[position] = cg_block_new(&func);

		for (position = 0;
		     position < 6;
		     position++) {
			add_branch(blocks[position], conditions[position], position + 1);
			add_jump(blocks[position], 7);
		}

		add_return(blocks[6]);
		add_return(blocks[7]);

		rv_finish_frame(&func);

		for (position = 0;
		     position < 6;
		     position++) {
			if (placed != 0)
				expect_branch_and_jump(__LINE__, blocks[position], inverses[position], 7, position + 1);
			else
				expect_branch_and_jump(__LINE__, blocks[position], conditions[position], position + 1, 7);
		}

		cg_func_free(&func);
		zc_arena_free(&arena);
	}

	/* Block 0: both ways go to the following block.  Block 1: the branch goes elsewhere and the jump to the following block.  Both are kept. */
	zc_arena_init(&arena, 4096);
	cg_func_init(&func, &arena, "kept");
	func.passes = IR_PASS_PLACE;
	for (position = 0;
	     position < 5;
	     position++)
		blocks[position] = cg_block_new(&func);

	add_branch(blocks[0], RV_CC_LT, 1);
	add_jump(blocks[0], 1);
	add_branch(blocks[1], RV_CC_GE, 4);
	add_jump(blocks[1], 2);

	/* Block 2 ends in a branch to the following block with no jump, block 3 in a jump with no branch. */
	add_branch(blocks[2], RV_CC_EQ, 3);
	add_jump(blocks[3], 4);
	add_return(blocks[4]);

	rv_finish_frame(&func);

	expect_branch_and_jump(__LINE__, blocks[0], RV_CC_LT, 1, 1);
	expect_branch_and_jump(__LINE__, blocks[1], RV_CC_GE, 4, 2);

	block = blocks[2];
	count = cg_inst_count(block);
	expect_u64(__LINE__, "branch alone count", count, 1);
	inst = cg_inst_at(block, count - 1);
	expect_u64(__LINE__, "branch alone opcode", inst->opcode, RV_BCC);
	expect_i64(__LINE__, "branch alone condition", inst->op[0].u.imm, RV_CC_EQ);
	expect_u64(__LINE__, "branch alone target", inst->op[3].u.block, 3);

	block = blocks[3];
	count = cg_inst_count(block);
	expect_u64(__LINE__, "jump alone count", count, 1);
	inst = cg_inst_at(block, count - 1);
	expect_u64(__LINE__, "jump alone opcode", inst->opcode, RV_J);
	expect_u64(__LINE__, "jump alone target", inst->op[0].u.block, 4);

	cg_func_free(&func);
	zc_arena_free(&arena);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_rv_frame_leaf();
	test_rv_frame_slots_alignment();
	test_rv_frame_callee_saved_gpr_fpr();
	test_rv_frame_outgoing_area();
	test_rv_frame_variadic_save_area();
	test_rv_frame_large();
	test_rv_frame_extreme_offsets();
	test_rv_frame_boundary_2064();
	test_rv_frame_alloca();
	test_rv_spill_code_gpr_fpr();
	test_rv_frame_fallthrough();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rv_frame");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
