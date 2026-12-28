/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the order of riscv64 instructions inside a block: which
 * instructions stay where they are, the class of every opcode, the registers
 * an instruction touches, the check of an order, the issue rules of the CPUs,
 * the cycles the model counts, the orders it chooses and the pass over a
 * function.
 *
 * Every expected value was worked out by hand from the rules of rv_sched.c
 * and from the timing of the CPU: a class and its cycles from the pipeline,
 * and a dependency from the registers and the memory the instruction touches.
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
#include "as/as.h"
#include "ld/ld.h"
#include "riscv64/rv.h"

/* The bit of a physical register in the register sets of the pass: x0 is bit 0. */
#define BIT(reg)	((uint64_t)1 << ((reg) - RV_X0))

/* The packed operand of a call: integer registers used and floating registers used (shifted by 4). */
#define PACK(gp, fp)	((int64_t)((gp) | ((fp) << 4)))

/* One opcode and the class it must have; RV_SC_LIMIT is the answer for an opcode with none. */
struct class_row {
	uint32_t opcode;
	unsigned kind;
};

static struct cg_inst make_empty(uint32_t opcode);
static struct cg_inst make_reg3(uint32_t opcode, cg_reg dest, cg_reg left, cg_reg right);
static struct cg_inst make_addi(cg_reg dest, cg_reg source, int64_t immediate);
static struct cg_inst make_load(uint32_t opcode, cg_reg dest, cg_reg base);
static struct cg_inst make_store(uint32_t opcode, cg_reg base, cg_reg value);
static struct cg_inst make_address(cg_reg dest, enum cg_sym_ref ref);
static struct cg_inst make_branch(cg_reg left, cg_reg right);
static struct cg_inst make_constant(cg_reg dest, int64_t value);
static struct cg_inst make_thread_local(uint32_t opcode, cg_reg dest);
static void expect_cost(int line, const struct cg_inst *insts, uint32_t count, const struct cg_inst *branch, int expected);
static void expect_choice(int line, const struct rv_tune *table, const struct cg_inst *insts, uint32_t count, const struct cg_inst *branch, const uint32_t *expected);
static void expect_barrier(int line, const struct cg_inst *inst, int expected);
static void expect_same_sets(int line, const struct cg_inst *inst);
static void expect_order(int line, const struct cg_inst *first, const struct cg_inst *second, int may_exchange);
static void expect_row(int line, const struct rv_tune *table, unsigned kind, unsigned busy, unsigned latency, unsigned waits_memory);
static void test_rv_sched_barriers(void);
static void test_rv_sched_classes(void);
static void test_rv_sched_regs(void);
static void test_rv_sched_dependencies(void);
static void test_rv_sched_order(void);
static void test_rv_sched_tables(void);
static void test_rv_sched_costs(void);
static void test_rv_sched_choices(void);
static void test_rv_sched_long_region(void);
static void test_rv_sched_pass(void);

/* Returns an instruction of an opcode without operands. */
static struct cg_inst
make_empty(
	uint32_t opcode)
{
	struct cg_inst inst;

	/* The instruction is all zero but its opcode. */
	memset(&inst, 0, sizeof(inst));
	inst.opcode = opcode;
	return inst;
}

/* Returns an instruction of the form op dest, left, right. */
static struct cg_inst
make_reg3(
	uint32_t opcode,
	cg_reg dest,
	cg_reg left,
	cg_reg right)
{
	struct cg_inst inst;

	/* Three registers. */
	inst = make_empty(opcode);
	inst.operand_count = 3;
	inst.op[0] = cg_opd_reg(dest, 8);
	inst.op[1] = cg_opd_reg(left, 8);
	inst.op[2] = cg_opd_reg(right, 8);
	return inst;
}

/* Returns an addi dest, source, immediate. */
static struct cg_inst
make_addi(
	cg_reg dest,
	cg_reg source,
	int64_t immediate)
{
	struct cg_inst inst;

	/* Two registers and an immediate. */
	inst = make_empty(RV_ADDI);
	inst.operand_count = 3;
	inst.op[0] = cg_opd_reg(dest, 8);
	inst.op[1] = cg_opd_reg(source, 8);
	inst.op[2] = cg_opd_imm(immediate, 8);
	return inst;
}

/* Returns a load of dest from the address in base. */
static struct cg_inst
make_load(
	uint32_t opcode,
	cg_reg dest,
	cg_reg base)
{
	struct cg_inst inst;

	/* The destination, then the memory. */
	inst = make_empty(opcode);
	inst.operand_count = 2;
	inst.op[0] = cg_opd_reg(dest, 8);
	inst.op[1] = cg_opd_mem(base, CG_REG_NONE, 1, 0, 8);
	return inst;
}

/* Returns a store of value at the address in base. */
static struct cg_inst
make_store(
	uint32_t opcode,
	cg_reg base,
	cg_reg value)
{
	struct cg_inst inst;

	/* The memory, then the value. */
	inst = make_empty(opcode);
	inst.operand_count = 2;
	inst.op[0] = cg_opd_mem(base, CG_REG_NONE, 1, 0, 8);
	inst.op[1] = cg_opd_reg(value, 8);
	return inst;
}

/* Returns the address of the module's first symbol, direct or through the GOT. */
static struct cg_inst
make_address(
	cg_reg dest,
	enum cg_sym_ref ref)
{
	struct cg_inst inst;

	/* The destination and the symbol. */
	inst = make_empty(RV_LA);
	inst.operand_count = 2;
	inst.op[0] = cg_opd_reg(dest, 8);
	inst.op[1] = cg_opd_sym(1, 0, ref);
	return inst;
}

/* Returns a branch taken when left and right differ. */
static struct cg_inst
make_branch(
	cg_reg left,
	cg_reg right)
{
	struct cg_inst inst;

	/* The condition, the two registers and the target. */
	inst = make_empty(RV_BCC);
	inst.operand_count = 4;
	inst.op[0] = cg_opd_imm(RV_CC_NE, 8);
	inst.op[1] = cg_opd_reg(left, 8);
	inst.op[2] = cg_opd_reg(right, 8);
	inst.op[3] = cg_opd_block(0);
	return inst;
}

/* Returns the building of a constant in dest. */
static struct cg_inst
make_constant(
	cg_reg dest,
	int64_t value)
{
	struct cg_inst inst;

	/* The destination and the constant. */
	inst = make_empty(RV_LI);
	inst.operand_count = 2;
	inst.op[0] = cg_opd_reg(dest, 8);
	inst.op[1] = cg_opd_imm(value, 8);
	return inst;
}

/* Returns the address of a thread-local symbol by the opcode of its model. */
static struct cg_inst
make_thread_local(
	uint32_t opcode,
	cg_reg dest)
{
	struct cg_inst inst;

	/* The destination and the symbol. */
	inst = make_empty(opcode);
	inst.operand_count = 2;
	inst.op[0] = cg_opd_reg(dest, 8);
	if (opcode == RV_TLS_IE)
		inst.op[1] = cg_opd_sym(1, 0, CG_REF_TLS_IE);
	else
		inst.op[1] = cg_opd_sym(1, 0, CG_REF_TLS_LE);
	return inst;
}

/* Checks the cycles the model counts for a region issued as it is written. */
static void
expect_cost(
	int line,
	const struct cg_inst *insts,
	uint32_t count,
	const struct cg_inst *branch,
	int expected)
{
	const struct rv_tune *table;
	uint32_t order[RV_SCHED_REGION_LIMIT];
	uint32_t index;
	int cost;

	/* Issues the instructions in the order they have. */
	table = rv_tune_for(ZC_TUNE_SUKUNA);
	for (index = 0; index < count; index++)
		order[index] = index;

	cost = rv_sched_cost(table, insts, count, order, branch);
	check_count++;
	if (cost != expected)
		check_fail_i64(__FILE__, line, "cycles", cost, expected);
}

/* Checks the order chosen for a region, and that choosing again gives the same. */
static void
expect_choice(
	int line,
	const struct rv_tune *table,
	const struct cg_inst *insts,
	uint32_t count,
	const struct cg_inst *branch,
	const uint32_t *expected)
{
	uint32_t order[RV_SCHED_REGION_LIMIT];
	uint32_t again[RV_SCHED_REGION_LIMIT];
	uint32_t index;
	int valid;

	/* Chooses twice. */
	rv_sched_choose(table, insts, count, branch, order);
	rv_sched_choose(table, insts, count, branch, again);

	/* The chosen order keeps the dependencies. */
	valid = rv_sched_order_is_valid(insts, count, order);
	check_count++;
	if (valid != 1)
		check_fail_i64(__FILE__, line, "valid order", valid, 1);

	/* Compares each place. */
	for (index = 0; index < count; index++) {
		check_count++;
		if (order[index] != expected[index])
			check_fail_u64(__FILE__, line, "instruction at a place", order[index], expected[index]);
		check_count++;
		if (again[index] != order[index])
			check_fail_u64(__FILE__, line, "second choice", again[index], order[index]);
	}
}

/* Checks whether an instruction stays where it is. */
static void
expect_barrier(
	int line,
	const struct cg_inst *inst,
	int expected)
{
	int barrier;

	/* Counts the check and names the line of the caller on a difference. */
	barrier = rv_sched_is_barrier(inst);
	check_count++;
	if (barrier != expected)
		check_fail_i64(__FILE__, line, "barrier", barrier, expected);
}

/* Checks that the register sets of the pass are those liveness computes. */
static void
expect_same_sets(
	int line,
	const struct cg_inst *inst)
{
	struct cg_regset used;
	struct cg_regset defined;
	uint64_t uses;
	uint64_t defs;
	cg_reg reg;
	int in_set;
	int in_mask;

	/* Asks both for the registers of the instruction. */
	cg_regset_init(&used, CG_VREG_BASE);
	cg_regset_init(&defined, CG_VREG_BASE);
	cg_inst_regs(inst, &rv_cg_target_ops, &used, &defined);
	rv_sched_regs(inst, &uses, &defs);

	/* Compares every physical register of the target. */
	for (reg = RV_X0; reg < RV_REG_LIMIT; reg++) {
		in_set = cg_regset_has(&used, reg);
		in_mask = 0;
		if ((uses & BIT(reg)) != 0)
			in_mask = 1;

		check_count++;
		if (in_set != in_mask)
			check_fail_u64(__FILE__, line, "read register", reg, 0);

		in_set = cg_regset_has(&defined, reg);
		in_mask = 0;
		if ((defs & BIT(reg)) != 0)
			in_mask = 1;

		check_count++;
		if (in_set != in_mask)
			check_fail_u64(__FILE__, line, "written register", reg, 0);
	}

	cg_regset_free(&used);
	cg_regset_free(&defined);
}

/* Checks whether two instructions may be exchanged: the original order is always valid. */
static void
expect_order(
	int line,
	const struct cg_inst *first,
	const struct cg_inst *second,
	int may_exchange)
{
	struct cg_inst pair[2];
	uint32_t same[2];
	uint32_t exchanged[2];
	int valid;

	/* Builds the region of the two instructions. */
	pair[0] = *first;
	pair[1] = *second;
	same[0] = 0;
	same[1] = 1;
	exchanged[0] = 1;
	exchanged[1] = 0;

	valid = rv_sched_order_is_valid(pair, 2, same);
	check_count++;
	if (valid != 1)
		check_fail_i64(__FILE__, line, "original order", valid, 1);

	valid = rv_sched_order_is_valid(pair, 2, exchanged);
	check_count++;
	if (valid != may_exchange)
		check_fail_i64(__FILE__, line, "exchanged order", valid, may_exchange);
}

/* Checks one row of a table of issue rules; no class of this CPU has a repeat time of its own. */
static void
expect_row(
	int line,
	const struct rv_tune *table,
	unsigned kind,
	unsigned busy,
	unsigned latency,
	unsigned waits_memory)
{
	const struct rv_class_timing *timing;

	/* The busy time, the latency and the wait of the class. */
	timing = &table->timing[kind];
	check_count++;
	if (timing->busy != busy)
		check_fail_u64(__FILE__, line, "busy", timing->busy, busy);
	check_count++;
	if (timing->latency != latency)
		check_fail_u64(__FILE__, line, "latency", timing->latency, latency);
	check_count++;
	if (timing->repeat != 0)
		check_fail_u64(__FILE__, line, "repeat", timing->repeat, 0);
	check_count++;
	if (timing->waits_memory != waits_memory)
		check_fail_u64(__FILE__, line, "waits for memory", timing->waits_memory, waits_memory);
}

/* Checks the instructions that stay where they are. */
static void
test_rv_sched_barriers(void)
{
	static const uint32_t stay[] = {
		RV_CALL, RV_CALLR, RV_TLS_GD, RV_ASM, RV_LR, RV_SC, RV_AMO, RV_CAS, RV_ATOMIC_SUBWORD,
		RV_FENCE, RV_TRAP, RV_SUB_SP, RV_SP_SAVE, RV_SP_RESTORE, RV_ALLOCA_ADDR, RV_BCC, RV_J,
		RV_JMP_TABLE, RV_JT_TARGET, RV_RET, RV_SLOTADDR, RV_OP_LIMIT
	};
	struct cg_inst inst;
	size_t index;

	/* Calls, asm, atomics, fences, traps, the stack, the ends of blocks and unknown opcodes. */
	for (index = 0; index < ZC_COUNTOF(stay); index++) {
		inst = make_empty(stay[index]);
		expect_barrier(__LINE__, &inst, 1);
	}

	/* Any write of the stack pointer stays, whatever the instruction. */
	inst = make_addi(RV_SP, RV_SP, 16);
	expect_barrier(__LINE__, &inst, 1);
	inst = make_load(RV_LD, RV_SP, RV_S0);
	expect_barrier(__LINE__, &inst, 1);

	/* A read of the stack pointer and a store on the stack may move. */
	inst = make_load(RV_LD, RV_X10, RV_SP);
	expect_barrier(__LINE__, &inst, 0);
	inst = make_store(RV_SD, RV_SP, RV_X10);
	expect_barrier(__LINE__, &inst, 0);
	inst = make_reg3(RV_ADD, RV_X10, RV_X11, RV_X12);
	expect_barrier(__LINE__, &inst, 0);
	inst = make_address(RV_X10, CG_REF_GOT);
	expect_barrier(__LINE__, &inst, 0);
}

/* Checks the class of every opcode of the target. */
static void
test_rv_sched_classes(void)
{
	static const struct class_row rows[] = {
		{ RV_MV, RV_SC_INT }, { RV_LI, RV_SC_INT }, { RV_LUI, RV_SC_INT }, { RV_LA, RV_SC_INT },
		{ RV_ADD, RV_SC_INT }, { RV_ADDW, RV_SC_INT }, { RV_SUB, RV_SC_INT }, { RV_SUBW, RV_SC_INT },
		{ RV_AND, RV_SC_INT }, { RV_OR, RV_SC_INT }, { RV_XOR, RV_SC_INT },
		{ RV_SLL, RV_SC_SHIFT }, { RV_SLLW, RV_SC_SHIFT }, { RV_SRL, RV_SC_SHIFT }, { RV_SRLW, RV_SC_SHIFT },
		{ RV_SRA, RV_SC_SHIFT }, { RV_SRAW, RV_SC_SHIFT }, { RV_SLT, RV_SC_INT }, { RV_SLTU, RV_SC_INT },
		{ RV_ADDI, RV_SC_INT }, { RV_ADDIW, RV_SC_INT }, { RV_ANDI, RV_SC_INT }, { RV_ORI, RV_SC_INT },
		{ RV_XORI, RV_SC_INT }, { RV_SLTI, RV_SC_INT }, { RV_SLTIU, RV_SC_INT },
		{ RV_SLLI, RV_SC_SHIFT }, { RV_SLLIW, RV_SC_SHIFT }, { RV_SRLI, RV_SC_SHIFT }, { RV_SRLIW, RV_SC_SHIFT },
		{ RV_SRAI, RV_SC_SHIFT }, { RV_SRAIW, RV_SC_SHIFT },
		{ RV_MUL, RV_SC_MUL }, { RV_MULW, RV_SC_MUL },
		{ RV_DIV, RV_SC_DIV }, { RV_DIVU, RV_SC_DIV }, { RV_DIVW, RV_SC_DIV }, { RV_DIVUW, RV_SC_DIV },
		{ RV_REM, RV_SC_DIV }, { RV_REMU, RV_SC_DIV }, { RV_REMW, RV_SC_DIV }, { RV_REMUW, RV_SC_DIV },
		{ RV_LB, RV_SC_LOAD }, { RV_LH, RV_SC_LOAD }, { RV_LW, RV_SC_LOAD }, { RV_LD, RV_SC_LOAD },
		{ RV_LBU, RV_SC_LOAD }, { RV_LHU, RV_SC_LOAD }, { RV_LWU, RV_SC_LOAD },
		{ RV_SB, RV_SC_STORE }, { RV_SH, RV_SC_STORE }, { RV_SW, RV_SC_STORE }, { RV_SD, RV_SC_STORE },
		{ RV_SLOTADDR, RV_SC_LIMIT },
		{ RV_BCC, RV_SC_BRANCH }, { RV_J, RV_SC_LIMIT }, { RV_JMP_TABLE, RV_SC_LIMIT }, { RV_JT_TARGET, RV_SC_LIMIT },
		{ RV_CALL, RV_SC_LIMIT }, { RV_CALLR, RV_SC_LIMIT }, { RV_RET, RV_SC_LIMIT },
		{ RV_SUB_SP, RV_SC_LIMIT }, { RV_ALLOCA_ADDR, RV_SC_LIMIT },
		{ RV_FLW, RV_SC_FLOAD }, { RV_FLD, RV_SC_FLOAD }, { RV_FSW, RV_SC_FSTORE }, { RV_FSD, RV_SC_FSTORE },
		{ RV_FMV_S, RV_SC_FMOVE }, { RV_FMV_D, RV_SC_FMOVE }, { RV_FNEG_S, RV_SC_FMOVE }, { RV_FNEG_D, RV_SC_FMOVE },
		{ RV_FADD_S, RV_SC_FARITH }, { RV_FADD_D, RV_SC_FARITH }, { RV_FSUB_S, RV_SC_FARITH }, { RV_FSUB_D, RV_SC_FARITH },
		{ RV_FMUL_S, RV_SC_FARITH }, { RV_FMUL_D, RV_SC_FARITH }, { RV_FDIV_S, RV_SC_FDIV_S }, { RV_FDIV_D, RV_SC_FDIV_D },
		{ RV_FEQ_S, RV_SC_FCMP }, { RV_FEQ_D, RV_SC_FCMP }, { RV_FLT_S, RV_SC_FCMP }, { RV_FLT_D, RV_SC_FCMP },
		{ RV_FLE_S, RV_SC_FCMP }, { RV_FLE_D, RV_SC_FCMP },
		{ RV_FCVT_S_D, RV_SC_FNARROW }, { RV_FCVT_D_S, RV_SC_FWIDEN },
		{ RV_FCVT_W_S, RV_SC_FTOI }, { RV_FCVT_WU_S, RV_SC_FTOI }, { RV_FCVT_L_S, RV_SC_FTOI }, { RV_FCVT_LU_S, RV_SC_FTOI },
		{ RV_FCVT_W_D, RV_SC_FTOI }, { RV_FCVT_WU_D, RV_SC_FTOI }, { RV_FCVT_L_D, RV_SC_FTOI }, { RV_FCVT_LU_D, RV_SC_FTOI },
		{ RV_FCVT_S_W, RV_SC_ITOF }, { RV_FCVT_S_WU, RV_SC_ITOF }, { RV_FCVT_S_L, RV_SC_ITOF }, { RV_FCVT_S_LU, RV_SC_ITOF },
		{ RV_FCVT_D_W, RV_SC_ITOF }, { RV_FCVT_D_WU, RV_SC_ITOF }, { RV_FCVT_D_L, RV_SC_ITOF }, { RV_FCVT_D_LU, RV_SC_ITOF },
		{ RV_FMV_X_W, RV_SC_FMOVE }, { RV_FMV_X_D, RV_SC_FMOVE }, { RV_FMV_W_X, RV_SC_FMOVE }, { RV_FMV_D_X, RV_SC_FMOVE },
		{ RV_SP_SAVE, RV_SC_LIMIT }, { RV_SP_RESTORE, RV_SC_LIMIT },
		{ RV_LR, RV_SC_LIMIT }, { RV_SC, RV_SC_LIMIT }, { RV_AMO, RV_SC_LIMIT }, { RV_FENCE, RV_SC_LIMIT },
		{ RV_CAS, RV_SC_LIMIT }, { RV_ATOMIC_SUBWORD, RV_SC_LIMIT },
		{ RV_TLS_LE, RV_SC_INT }, { RV_TLS_IE, RV_SC_INT }, { RV_TLS_GD, RV_SC_LIMIT },
		{ RV_ASM, RV_SC_LIMIT }, { RV_TRAP, RV_SC_LIMIT },
		{ RV_MULHU, RV_SC_MUL }, { RV_MULH, RV_SC_MUL }
	};
	unsigned char seen[RV_OP_LIMIT];
	struct cg_inst inst;
	size_t index;
	unsigned kind;
	int barrier;

	/* Every opcode of the target is in the table once. */
	CHECK_U64(ZC_COUNTOF(rows), RV_OP_LIMIT - RV_MV);
	memset(seen, 0, sizeof(seen));
	for (index = 0; index < ZC_COUNTOF(rows); index++) {
		CHECK_U64(seen[rows[index].opcode], 0);
		seen[rows[index].opcode] = 1;

		inst = make_empty(rows[index].opcode);
		kind = rv_sched_class(&inst);
		check_count++;
		if (kind != rows[index].kind)
			check_fail_u64(__FILE__, __LINE__, "class of the opcode in this row", rows[index].opcode, rows[index].kind);

		/* An instruction is either a barrier or has a class, and nothing is left undecided. */
		barrier = rv_sched_is_barrier(&inst);
		check_count++;
		if (barrier == 0 && kind >= RV_SC_BRANCH)
			check_fail_u64(__FILE__, __LINE__, "movable instruction without a class", rows[index].opcode, 0);
	}

	/* An address through the GOT ends with a load. */
	inst = make_address(RV_X10, CG_REF_GOT);
	CHECK_U64(rv_sched_class(&inst), RV_SC_LOAD);
	inst = make_address(RV_X10, CG_REF_PCREL);
	CHECK_U64(rv_sched_class(&inst), RV_SC_INT);
}

/* Checks that the registers of the pass are those of liveness. */
static void
test_rv_sched_regs(void)
{
	static struct cg_asm description;
	struct cg_inst inst;
	uint64_t uses;
	uint64_t defs;

	/* Named operands, a memory operand, x0 and the registers of floating point. */
	inst = make_reg3(RV_ADD, RV_X10, RV_X11, RV_X12);
	expect_same_sets(__LINE__, &inst);
	rv_sched_regs(&inst, &uses, &defs);
	CHECK_U64(uses, BIT(RV_X11) | BIT(RV_X12));
	CHECK_U64(defs, BIT(RV_X10));

	inst = make_reg3(RV_ADD, RV_X10, RV_ZERO, RV_X12);
	expect_same_sets(__LINE__, &inst);
	rv_sched_regs(&inst, &uses, &defs);
	CHECK_U64(uses, BIT(RV_X12));

	inst = make_addi(RV_ZERO, RV_X11, 0);
	rv_sched_regs(&inst, &uses, &defs);
	CHECK_U64(defs, 0);

	inst = make_load(RV_LD, RV_X10, RV_S0);
	expect_same_sets(__LINE__, &inst);
	inst = make_store(RV_SW, RV_X11, RV_X12);
	expect_same_sets(__LINE__, &inst);
	inst = make_load(RV_FLD, RV_F0, RV_X10);
	expect_same_sets(__LINE__, &inst);
	inst = make_store(RV_FSD, RV_X10, RV_F31);
	expect_same_sets(__LINE__, &inst);
	rv_sched_regs(&inst, &uses, &defs);
	CHECK_U64(uses, BIT(RV_X10) | BIT(RV_F31));
	CHECK_U64(defs, 0);

	/* A call reads its argument registers and destroys the registers the convention lets it. */
	inst = make_empty(RV_CALL);
	inst.operand_count = 2;
	inst.op[0] = cg_opd_sym(1, 0, CG_REF_CALL);
	inst.op[1] = cg_opd_imm(PACK(2, 1), 8);
	expect_same_sets(__LINE__, &inst);

	/* A return reads its result registers; a general-dynamic TLS call writes them. */
	inst = make_empty(RV_RET);
	inst.operand_count = 1;
	inst.op[0] = cg_opd_imm(1, 8);
	expect_same_sets(__LINE__, &inst);
	inst = make_empty(RV_TLS_GD);
	inst.operand_count = 1;
	inst.op[0] = cg_opd_reg(RV_X10, 8);
	expect_same_sets(__LINE__, &inst);

	/* A compare and exchange writes before it reads; a sub-word atomic reads and writes t0 to t2. */
	inst = make_empty(RV_CAS);
	inst.operand_count = 4;
	inst.op[0] = cg_opd_reg(RV_X10, 8);
	inst.op[1] = cg_opd_reg(RV_X11, 8);
	inst.op[2] = cg_opd_reg(RV_X12, 8);
	inst.op[3] = cg_opd_reg(RV_X13, 8);
	expect_same_sets(__LINE__, &inst);
	inst = make_reg3(RV_ATOMIC_SUBWORD, RV_X5, RV_X6, RV_X7);
	expect_same_sets(__LINE__, &inst);

	/* An asm statement names its registers in its description. */
	description.uses[0] = RV_X10;
	description.uses[1] = CG_REG_NONE;
	description.defs[0] = RV_X11;
	description.defs[1] = CG_REG_NONE;
	description.clobbers[0] = RV_F0;
	description.clobbers[1] = CG_REG_NONE;
	inst = make_empty(RV_ASM);
	inst.inline_asm = &description;
	expect_same_sets(__LINE__, &inst);
	rv_sched_regs(&inst, &uses, &defs);
	CHECK_U64(uses, BIT(RV_X10));
	CHECK_U64(defs, BIT(RV_X11) | BIT(RV_F0));
}

/* Checks which pairs of instructions keep their order. */
static void
test_rv_sched_dependencies(void)
{
	struct cg_inst first;
	struct cg_inst second;

	/* Read after write. */
	first = make_reg3(RV_ADD, RV_X10, RV_X11, RV_X12);
	second = make_reg3(RV_SUB, RV_X13, RV_X10, RV_X12);
	expect_order(__LINE__, &first, &second, 0);

	/* Write after read. */
	first = make_reg3(RV_ADD, RV_X10, RV_X11, RV_X12);
	second = make_reg3(RV_SUB, RV_X11, RV_X13, RV_X14);
	expect_order(__LINE__, &first, &second, 0);

	/* Write after write. */
	first = make_reg3(RV_ADD, RV_X10, RV_X11, RV_X12);
	second = make_reg3(RV_SUB, RV_X10, RV_X13, RV_X14);
	expect_order(__LINE__, &first, &second, 0);

	/* Reading the same register, and writing x0, make no dependency. */
	first = make_reg3(RV_ADD, RV_X10, RV_X11, RV_X12);
	second = make_reg3(RV_SUB, RV_X13, RV_X11, RV_X12);
	expect_order(__LINE__, &first, &second, 1);
	first = make_addi(RV_ZERO, RV_X11, 0);
	second = make_reg3(RV_SUB, RV_X13, RV_ZERO, RV_X12);
	expect_order(__LINE__, &first, &second, 1);

	/* No access to memory passes another, a load among them. */
	first = make_load(RV_LD, RV_X10, RV_X11);
	second = make_load(RV_LD, RV_X12, RV_X13);
	expect_order(__LINE__, &first, &second, 0);
	first = make_store(RV_SD, RV_X11, RV_X10);
	second = make_load(RV_FLW, RV_F0, RV_X13);
	expect_order(__LINE__, &first, &second, 0);
	first = make_store(RV_FSW, RV_X11, RV_F1);
	second = make_store(RV_SB, RV_X13, RV_X14);
	expect_order(__LINE__, &first, &second, 0);

	/* The GOT is memory, a direct address is not. */
	first = make_address(RV_X10, CG_REF_GOT);
	second = make_store(RV_SD, RV_X11, RV_X12);
	expect_order(__LINE__, &first, &second, 0);
	first = make_address(RV_X10, CG_REF_PCREL);
	expect_order(__LINE__, &first, &second, 1);
	first = make_empty(RV_TLS_IE);
	first.operand_count = 2;
	first.op[0] = cg_opd_reg(RV_X10, 8);
	first.op[1] = cg_opd_sym(1, 0, CG_REF_TLS_IE);
	expect_order(__LINE__, &first, &second, 0);
	first.opcode = RV_TLS_LE;
	first.op[1] = cg_opd_sym(1, 0, CG_REF_TLS_LE);
	expect_order(__LINE__, &first, &second, 1);

	/* A load passes an independent integer operation. */
	first = make_load(RV_LD, RV_X10, RV_X11);
	second = make_reg3(RV_ADD, RV_X12, RV_X13, RV_X14);
	expect_order(__LINE__, &first, &second, 1);
}

/* Checks the check of an order: a permutation, its dependencies, barriers and the length of a region. */
static void
test_rv_sched_order(void)
{
	struct cg_inst insts[RV_SCHED_REGION_LIMIT + 1];
	uint32_t order[RV_SCHED_REGION_LIMIT + 1];
	uint32_t index;
	int valid;

	/* Three instructions of which only the first two depend. */
	insts[0] = make_reg3(RV_ADD, RV_X10, RV_X11, RV_X12);
	insts[1] = make_reg3(RV_ADD, RV_X13, RV_X10, RV_X12);
	insts[2] = make_reg3(RV_ADD, RV_X14, RV_X15, RV_X16);
	order[0] = 2;
	order[1] = 0;
	order[2] = 1;
	valid = rv_sched_order_is_valid(insts, 3, order);
	CHECK_I64(valid, 1);
	order[0] = 0;
	order[1] = 2;
	order[2] = 1;
	valid = rv_sched_order_is_valid(insts, 3, order);
	CHECK_I64(valid, 1);
	order[0] = 1;
	order[1] = 0;
	order[2] = 2;
	valid = rv_sched_order_is_valid(insts, 3, order);
	CHECK_I64(valid, 0);

	/* Not a permutation: one instruction twice, or one out of range. */
	order[0] = 0;
	order[1] = 1;
	order[2] = 1;
	valid = rv_sched_order_is_valid(insts, 3, order);
	CHECK_I64(valid, 0);
	order[2] = 3;
	valid = rv_sched_order_is_valid(insts, 3, order);
	CHECK_I64(valid, 0);

	/* A barrier is in no region, even one that keeps its order. */
	insts[2] = make_empty(RV_FENCE);
	order[2] = 2;
	valid = rv_sched_order_is_valid(insts, 3, order);
	CHECK_I64(valid, 0);

	/* A region holds as many as the limit and not one more; an empty one is valid. */
	for (index = 0; index <= RV_SCHED_REGION_LIMIT; index++) {
		insts[index] = make_addi(RV_ZERO, RV_X11, 0);
		order[index] = index;
	}
	valid = rv_sched_order_is_valid(insts, RV_SCHED_REGION_LIMIT, order);
	CHECK_I64(valid, 1);
	valid = rv_sched_order_is_valid(insts, RV_SCHED_REGION_LIMIT + 1, order);
	CHECK_I64(valid, 0);
	valid = rv_sched_order_is_valid(insts, 0, order);
	CHECK_I64(valid, 1);
}

/* Checks the issue rules of the CPUs, in cycles. */
static void
test_rv_sched_tables(void)
{
	const struct rv_tune *table;
	unsigned older;
	unsigned younger;
	unsigned expected;

	/* Without a CPU there are no rules. */
	table = rv_tune_for(ZC_TUNE_NONE);
	CHECK(table == NULL);

	table = rv_tune_for(ZC_TUNE_SUKUNA);
	CHECK(table != NULL);
	if (table == NULL)
		return;

	/* Each class: the cycles it keeps the pipeline, the cycles to its result, and whether it waits for memory. */
	expect_row(__LINE__, table, RV_SC_INT, 1, 1, 0);
	expect_row(__LINE__, table, RV_SC_SHIFT, 2, 2, 1);
	expect_row(__LINE__, table, RV_SC_MUL, 6, 6, 1);
	expect_row(__LINE__, table, RV_SC_DIV, 68, 68, 1);
	expect_row(__LINE__, table, RV_SC_LOAD, 1, 4, 0);
	expect_row(__LINE__, table, RV_SC_STORE, 1, 0, 0);
	expect_row(__LINE__, table, RV_SC_FLOAD, 1, 4, 0);
	expect_row(__LINE__, table, RV_SC_FSTORE, 1, 0, 0);
	expect_row(__LINE__, table, RV_SC_FARITH, 23, 23, 1);
	expect_row(__LINE__, table, RV_SC_FDIV_S, 39, 39, 1);
	expect_row(__LINE__, table, RV_SC_FDIV_D, 68, 68, 1);
	expect_row(__LINE__, table, RV_SC_FMOVE, 4, 4, 1);
	expect_row(__LINE__, table, RV_SC_FCMP, 5, 5, 1);
	expect_row(__LINE__, table, RV_SC_ITOF, 10, 10, 1);
	expect_row(__LINE__, table, RV_SC_FTOI, 9, 9, 1);
	expect_row(__LINE__, table, RV_SC_FWIDEN, 5, 5, 1);
	expect_row(__LINE__, table, RV_SC_FNARROW, 9, 9, 1);
	expect_row(__LINE__, table, RV_SC_BRANCH, 1, 0, 0);
	CHECK_U64(table->memory_wait, 4);
	CHECK_U64(table->memory_hold, 4);

	/* Only an older integer operation with a younger integer load or store issue together. */
	for (older = 0; older < RV_SC_LIMIT; older++) {
		for (younger = 0; younger < RV_SC_LIMIT; younger++) {
			expected = 0;
			if (older == RV_SC_INT && (younger == RV_SC_LOAD || younger == RV_SC_STORE))
				expected = 1;
			CHECK_U64(table->pair[older][younger], expected);
		}
	}
}

/* Checks the cycles the model counts: waits of loads, pairs, waits for memory, branches and expansions. */
static void
test_rv_sched_costs(void)
{
	struct cg_inst insts[8];
	struct cg_inst branch;

	/* A use of a load issues four cycles after it. */
	insts[0] = make_load(RV_LD, RV_X10, RV_S0);
	insts[1] = make_reg3(RV_ADD, RV_X11, RV_X10, RV_X12);
	expect_cost(__LINE__, insts, 2, NULL, 5);

	/* An integer instruction between them costs nothing; a second one does, the hold being over. */
	insts[1] = make_addi(RV_X13, RV_X13, 1);
	insts[2] = make_reg3(RV_ADD, RV_X11, RV_X10, RV_X12);
	expect_cost(__LINE__, insts, 3, NULL, 5);
	insts[2] = make_addi(RV_X14, RV_X14, 1);
	insts[3] = make_reg3(RV_ADD, RV_X11, RV_X10, RV_X12);
	expect_cost(__LINE__, insts, 4, NULL, 6);
	insts[3] = make_addi(RV_X15, RV_X15, 1);
	insts[4] = make_reg3(RV_ADD, RV_X11, RV_X10, RV_X12);
	expect_cost(__LINE__, insts, 5, NULL, 7);

	/* Loads between them cost nothing; the use after them then holds what follows until four cycles after the last load. */
	insts[1] = make_load(RV_LD, RV_X13, RV_S0);
	insts[2] = make_reg3(RV_ADD, RV_X11, RV_X10, RV_X12);
	expect_cost(__LINE__, insts, 3, NULL, 5);
	insts[2] = make_load(RV_LD, RV_X14, RV_S0);
	insts[3] = make_reg3(RV_ADD, RV_X11, RV_X10, RV_X12);
	expect_cost(__LINE__, insts, 4, NULL, 6);
	insts[3] = make_load(RV_LD, RV_X15, RV_S0);
	insts[4] = make_reg3(RV_ADD, RV_X11, RV_X10, RV_X12);
	expect_cost(__LINE__, insts, 5, NULL, 7);

	/* An integer operation and a load or store that neither reads nor writes its result issue together. */
	insts[0] = make_reg3(RV_ADD, RV_X11, RV_X12, RV_X13);
	insts[1] = make_load(RV_LD, RV_X10, RV_S0);
	expect_cost(__LINE__, insts, 2, NULL, 1);
	insts[1] = make_load(RV_LD, RV_X10, RV_X11);
	expect_cost(__LINE__, insts, 2, NULL, 2);
	insts[1] = make_load(RV_LD, RV_X11, RV_S0);
	expect_cost(__LINE__, insts, 2, NULL, 2);
	insts[1] = make_store(RV_SD, RV_S0, RV_X14);
	expect_cost(__LINE__, insts, 2, NULL, 1);
	insts[1] = make_store(RV_SD, RV_S0, RV_X11);
	expect_cost(__LINE__, insts, 2, NULL, 2);
	insts[1] = make_load(RV_FLD, RV_F0, RV_S0);
	expect_cost(__LINE__, insts, 2, NULL, 2);

	/* In the other order they do not pair, and the integer operation holds what follows. */
	insts[0] = make_load(RV_LD, RV_X10, RV_S0);
	insts[1] = make_reg3(RV_ADD, RV_X11, RV_X12, RV_X13);
	expect_cost(__LINE__, insts, 2, NULL, 4);

	/* A shift and a multiplication wait for the last memory access; before it they do not. */
	insts[1] = make_reg3(RV_SLL, RV_X11, RV_X12, RV_X13);
	expect_cost(__LINE__, insts, 2, NULL, 6);
	insts[1] = make_reg3(RV_MUL, RV_X11, RV_X12, RV_X13);
	expect_cost(__LINE__, insts, 2, NULL, 10);
	insts[0] = make_reg3(RV_SLL, RV_X11, RV_X12, RV_X13);
	insts[1] = make_load(RV_LD, RV_X10, RV_S0);
	expect_cost(__LINE__, insts, 2, NULL, 3);

	/* The branch after a region waits for the registers it compares, and is held like an integer operation. */
	insts[0] = make_addi(RV_X11, RV_X11, 1);
	insts[1] = make_load(RV_LD, RV_X10, RV_S0);
	expect_cost(__LINE__, insts, 2, NULL, 1);
	branch = make_branch(RV_X10, RV_ZERO);
	expect_cost(__LINE__, insts, 2, &branch, 5);
	branch = make_branch(RV_X11, RV_ZERO);
	expect_cost(__LINE__, insts, 2, &branch, 4);
	insts[0] = make_load(RV_LD, RV_X10, RV_S0);
	insts[1] = make_addi(RV_X11, RV_X11, 1);
	expect_cost(__LINE__, insts, 2, &branch, 5);

	/* An address takes two machine instructions, the second held after a load; through the GOT it ends with a load. */
	insts[0] = make_address(RV_X15, CG_REF_PCREL);
	expect_cost(__LINE__, insts, 1, NULL, 2);
	insts[1] = make_reg3(RV_ADD, RV_X11, RV_X15, RV_X12);
	expect_cost(__LINE__, insts, 2, NULL, 3);
	insts[0] = make_load(RV_LD, RV_X10, RV_S0);
	insts[1] = make_address(RV_X15, CG_REF_PCREL);
	expect_cost(__LINE__, insts, 2, NULL, 5);
	insts[0] = make_address(RV_X15, CG_REF_GOT);
	expect_cost(__LINE__, insts, 1, NULL, 2);
	insts[1] = make_reg3(RV_ADD, RV_X11, RV_X15, RV_X12);
	expect_cost(__LINE__, insts, 2, NULL, 6);

	/* 0x12345 is lui and addiw; the last of them can be the older of a pair. */
	insts[0] = make_constant(RV_X10, 0x12345);
	expect_cost(__LINE__, insts, 1, NULL, 2);
	insts[1] = make_load(RV_LD, RV_X11, RV_S0);
	expect_cost(__LINE__, insts, 2, NULL, 2);
	insts[0] = make_constant(RV_X10, 5);
	expect_cost(__LINE__, insts, 2, NULL, 1);

	/* Local-exec is three additions; initial-exec has a load in the middle, so its result waits for it. */
	insts[0] = make_thread_local(RV_TLS_LE, RV_X10);
	expect_cost(__LINE__, insts, 1, NULL, 3);
	insts[0] = make_thread_local(RV_TLS_IE, RV_X10);
	expect_cost(__LINE__, insts, 1, NULL, 6);
	insts[1] = make_reg3(RV_ADD, RV_X11, RV_X10, RV_X12);
	expect_cost(__LINE__, insts, 2, NULL, 7);
}

/* Checks the orders chosen, and a table whose floating point does not keep the pipeline. */
static void
test_rv_sched_choices(void)
{
	static const uint32_t as_written[] = { 0, 1, 2, 3 };
	static const uint32_t loads_first[] = { 0, 2, 1, 3 };
	static const uint32_t last_two_exchanged[] = { 0, 2, 1 };
	struct rv_tune overtaking;
	const struct rv_tune *table;
	struct cg_inst insts[4];
	unsigned kind;

	table = rv_tune_for(ZC_TUNE_SUKUNA);
	if (table == NULL)
		return;

	/* The second load goes between the first and its use: 6 cycles instead of 10. */
	insts[0] = make_load(RV_LD, RV_X10, RV_S0);
	insts[1] = make_reg3(RV_ADD, RV_X11, RV_X10, RV_X10);
	insts[2] = make_load(RV_LD, RV_X12, RV_S0);
	insts[3] = make_reg3(RV_ADD, RV_X13, RV_X12, RV_X12);
	expect_choice(__LINE__, table, insts, 4, NULL, loads_first);

	/* An independent integer operation goes between a load and its use: 5 instead of 6. */
	insts[2] = make_addi(RV_X12, RV_X12, 1);
	expect_choice(__LINE__, table, insts, 3, NULL, last_two_exchanged);

	/* It also goes before a shift, which waits for the load: 6 instead of 7. */
	insts[1] = make_reg3(RV_SLL, RV_X11, RV_X13, RV_X14);
	expect_choice(__LINE__, table, insts, 3, NULL, last_two_exchanged);

	/* The same after a store: 6 instead of 7. */
	insts[0] = make_store(RV_SD, RV_S0, RV_X10);
	insts[1] = make_reg3(RV_SLL, RV_X11, RV_X13, RV_X14);
	expect_choice(__LINE__, table, insts, 3, NULL, last_two_exchanged);

	/* An integer operation goes before a floating-point one that waits for the load: 27 instead of 28. */
	insts[0] = make_load(RV_LD, RV_X10, RV_S0);
	insts[1] = make_reg3(RV_FADD_D, RV_F0, RV_F1, RV_F2);
	insts[2] = make_addi(RV_X12, RV_X12, 1);
	expect_choice(__LINE__, table, insts, 3, NULL, last_two_exchanged);

	/* A load before an independent addition stays first: no list prefers the addition. */
	insts[1] = make_addi(RV_X11, RV_X11, 1);
	expect_choice(__LINE__, table, insts, 2, NULL, as_written);

	/* Nothing is cheaper than 11 cycles here, so the order stays. */
	insts[0] = make_reg3(RV_MUL, RV_X11, RV_X12, RV_X13);
	insts[1] = make_load(RV_LD, RV_X10, RV_S0);
	insts[2] = make_reg3(RV_ADD, RV_X14, RV_X10, RV_X10);
	expect_choice(__LINE__, table, insts, 3, NULL, as_written);

	/* A dependent floating-point pair and a multiplication: the CPU's units stay busy, so no order is cheaper. */
	insts[0] = make_reg3(RV_FADD_D, RV_F0, RV_F1, RV_F2);
	insts[1] = make_reg3(RV_FADD_D, RV_F3, RV_F0, RV_F4);
	insts[2] = make_reg3(RV_MUL, RV_X10, RV_X11, RV_X12);
	expect_choice(__LINE__, table, insts, 3, NULL, as_written);

	/* When an addition passes the next instruction, the multiplication fills the wait for its result: 20 instead of 26. */
	overtaking = *table;
	kind = RV_SC_FARITH;
	overtaking.timing[kind].busy = 1;
	overtaking.timing[kind].latency = 19;
	overtaking.timing[kind].waits_memory = 0;
	expect_choice(__LINE__, &overtaking, insts, 3, NULL, last_two_exchanged);
}

/* Checks that a run longer than one region is ordered region by region, keeping every dependency. */
static void
test_rv_sched_long_region(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst original[100];
	struct cg_inst *inst;
	uint32_t order[RV_SCHED_REGION_LIMIT];
	unsigned char seen[100];
	uint32_t index;
	uint32_t start;
	uint32_t count;
	uint32_t identity;
	uint32_t moved;
	int valid;

	/* Twenty five groups of two loads, each with an addition that uses it at once; every instruction has a number. */
	zc_arena_init(&arena, 0);
	cg_func_init(&func, &arena, "long");
	block = cg_block_new(&func);
	for (index = 0; index < 100; index++) {
		if ((index & 1U) == 0) {
			inst = cg_append(block, RV_LD, 2, NULL);
			inst->op[0] = cg_opd_reg(RV_X10 + (index & 2U), 8);
			inst->op[1] = cg_opd_mem(RV_S0, CG_REG_NONE, 1, (int64_t)index, 8);
		} else {
			inst = cg_append(block, RV_ADDI, 3, NULL);
			inst->op[0] = cg_opd_reg(RV_X11 + ((index - 1U) & 2U), 8);
			inst->op[1] = cg_opd_reg(RV_X10 + ((index - 1U) & 2U), 8);
			inst->op[2] = cg_opd_imm((int64_t)index, 8);
		}

		original[index] = *inst;
	}

	rv_schedule(&func, ZC_TUNE_SUKUNA);

	/* Each region of 64 and of the rest holds its own instructions, in an order that keeps the dependencies. */
	block = cg_block_at(&func, 0);
	count = cg_inst_count(block);
	CHECK_U64(count, 100);
	moved = 0;
	memset(seen, 0, sizeof(seen));
	for (start = 0; start < count; start += RV_SCHED_REGION_LIMIT) {
		for (index = start; index < count && index < start + RV_SCHED_REGION_LIMIT; index++) {
			inst = cg_inst_at(block, index);
			if (inst->opcode == RV_LD)
				identity = (uint32_t)inst->op[1].u.mem.disp;
			else
				identity = (uint32_t)inst->op[2].u.imm;

			CHECK(identity >= start && identity < start + RV_SCHED_REGION_LIMIT);
			CHECK_U64(seen[identity], 0);
			seen[identity] = 1;
			order[index - start] = identity - start;
			if (identity != index)
				moved++;
		}

		valid = rv_sched_order_is_valid(&original[start], index - start, order);
		CHECK_I64(valid, 1);
	}

	/* The loads moved away from their uses. */
	CHECK(moved != 0);

	cg_func_free(&func);
	zc_arena_free(&arena);
}

/* Checks that the pass keeps the order of dependent instructions, over barriers and a run longer than one region. */
static void
test_rv_sched_pass(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t index;
	uint32_t count;

	/* A block of 70 loads and uses with a fence in the middle, longer than one region on each side of it. */
	zc_arena_init(&arena, 0);
	cg_func_init(&func, &arena, "pass");
	block = cg_block_new(&func);
	for (index = 0; index < 150; index++) {
		if (index == 75) {
			inst = cg_append(block, RV_FENCE, 1, NULL);
			inst->op[0] = cg_opd_imm(0x33, 4);
			continue;
		}

		inst = cg_append(block, RV_ADDI, 3, NULL);
		inst->op[0] = cg_opd_reg(RV_X10, 8);
		inst->op[1] = cg_opd_reg(RV_X10, 8);
		inst->op[2] = cg_opd_imm((int64_t)index, 8);
	}

	/* An empty block and a block of one instruction have nothing to order. */
	cg_block_new(&func);
	block = cg_block_new(&func);
	inst = cg_append(block, RV_RET, 1, NULL);
	inst->op[0] = cg_opd_imm(0, 8);

	rv_schedule(&func, ZC_TUNE_NONE);
	rv_schedule(&func, ZC_TUNE_SUKUNA);

	/* Every instruction is where it was. */
	block = cg_block_at(&func, 0);
	count = cg_inst_count(block);
	CHECK_U64(count, 150);
	for (index = 0; index < count; index++) {
		inst = cg_inst_at(block, index);
		if (index == 75) {
			CHECK_U64(inst->opcode, RV_FENCE);
			continue;
		}

		CHECK_U64(inst->opcode, RV_ADDI);
		CHECK_I64(inst->op[2].u.imm, (int64_t)index);
	}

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
	test_rv_sched_barriers();
	test_rv_sched_classes();
	test_rv_sched_regs();
	test_rv_sched_dependencies();
	test_rv_sched_order();
	test_rv_sched_tables();
	test_rv_sched_costs();
	test_rv_sched_choices();
	test_rv_sched_long_region();
	test_rv_sched_pass();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rv_sched");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
