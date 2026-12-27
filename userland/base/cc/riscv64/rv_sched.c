/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The order of the instructions inside a block, for a riscv64 CPU whose issue
 * rules rv_tune.c gives.  It runs after registers are allocated and the frame
 * is laid out, so it adds no instruction, removes none and changes no
 * register.
 *
 * A block is cut into regions at the instructions that stay where they are
 * (calls, asm, atomics, fences, traps, writes of the stack pointer, the ends of
 * blocks and any opcode without a class), and a region holds at most
 * RV_SCHED_REGION_LIMIT instructions.  Within a region two instructions keep
 * their order when one writes a register the other reads or writes, or when
 * both access memory: no access to memory passes another, which also keeps
 * the order of volatile and device accesses.  Every order chosen is checked
 * against these rules before it is used.
 *
 * No order is chosen yet: every region keeps its own order.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "cg/cg.h"
#include "riscv64/rv.h"

/* The bit of a physical register in a set of registers: x0 is bit 0. */
#define RV_SCHED_BIT(reg)	((uint64_t)1 << ((reg) - RV_X0))

static void rv_sched_add_register(uint64_t *set, cg_reg reg);
static void rv_sched_add_list(uint64_t *set, const cg_reg *list);
static int rv_sched_is_memory(const struct cg_inst *inst);
static int rv_sched_depend(const struct cg_inst *first, const struct cg_inst *second);
static void rv_sched_region(struct cg_block *block, uint32_t start, uint32_t count);

/*
 * Orders the instructions inside the blocks of an allocated function for the
 * CPU tune names; nothing changes for a CPU without issue rules.
 */
void
rv_schedule(
	struct cg_func *func,
	enum zc_tune tune)
{
	const struct rv_tune *table;
	struct cg_block *block;
	uint32_t block_number;
	uint32_t count;
	uint32_t index;
	uint32_t start;
	int barrier;

	/* A CPU without issue rules keeps the order the selection made. */
	table = rv_tune_for(tune);
	if (table == NULL)
		return;

	/* Cuts each block into regions between the instructions that stay where they are. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		count = cg_inst_count(block);
		start = 0;

		for (index = 0; index < count; index++) {
			/* A region that is full ends before this instruction. */
			if (index - start == RV_SCHED_REGION_LIMIT) {
				rv_sched_region(block, start, index - start);
				start = index;
			}

			/* A barrier ends the region before it, and the next one starts after it. */
			barrier = rv_sched_is_barrier(cg_inst_at(block, index));
			if (barrier != 0) {
				rv_sched_region(block, start, index - start);
				start = index + 1;
			}
		}

		/* The last region of the block ends with it. */
		rv_sched_region(block, start, count - start);
	}
}

/*
 * Tells whether an instruction stays where it is, with nothing moved across
 * it: 1 or 0.
 */
int
rv_sched_is_barrier(
	const struct cg_inst *inst)
{
	uint64_t uses;
	uint64_t defs;
	unsigned kind;

	/* An opcode without a class is not moved, so a new opcode stays put until it is given one. */
	kind = rv_sched_class(inst);
	if (kind == RV_SC_LIMIT)
		return 1;

	/* A branch ends the block. */
	if (kind == RV_SC_BRANCH)
		return 1;

	/*
	 * A write of the stack pointer releases or takes stack memory: a load of
	 * a saved register must not move below it, or a signal could overwrite
	 * the value before it is read.
	 */
	rv_sched_regs(inst, &uses, &defs);
	if ((defs & RV_SCHED_BIT(RV_SP)) != 0)
		return 1;

	/* Succeeded: the instruction may move within its region. */
	return 0;
}

/*
 * Returns the class of an instruction (enum rv_sched_class), or RV_SC_LIMIT
 * for an instruction the issue model has no class for.  An instruction that
 * expands to several machine instructions has the class of the last one.
 * Calls, asm, atomics, fences, traps, the other ends of blocks and the
 * instructions that manage the stack have no class.
 */
unsigned
rv_sched_class(
	const struct cg_inst *inst)
{
	/* Picks the class by the opcode. */
	switch (inst->opcode) {
	case RV_MV:
	case RV_LI:
	case RV_LUI:
	case RV_TLS_LE:
	case RV_TLS_IE:
	case RV_ADD:
	case RV_ADDW:
	case RV_SUB:
	case RV_SUBW:
	case RV_AND:
	case RV_OR:
	case RV_XOR:
	case RV_SLT:
	case RV_SLTU:
	case RV_ADDI:
	case RV_ADDIW:
	case RV_ANDI:
	case RV_ORI:
	case RV_XORI:
	case RV_SLTI:
	case RV_SLTIU:
		return RV_SC_INT;

	case RV_LA:
		/* An address from the GOT ends with a load of its slot. */
		if (inst->op[1].kind == CG_OPD_SYM && inst->op[1].u.sym.ref == CG_REF_GOT)
			return RV_SC_LOAD;
		return RV_SC_INT;

	case RV_SLL:
	case RV_SLLW:
	case RV_SRL:
	case RV_SRLW:
	case RV_SRA:
	case RV_SRAW:
	case RV_SLLI:
	case RV_SLLIW:
	case RV_SRLI:
	case RV_SRLIW:
	case RV_SRAI:
	case RV_SRAIW:
		return RV_SC_SHIFT;

	case RV_MUL:
	case RV_MULW:
	case RV_MULHU:
	case RV_MULH:
		return RV_SC_MUL;

	case RV_DIV:
	case RV_DIVU:
	case RV_DIVW:
	case RV_DIVUW:
	case RV_REM:
	case RV_REMU:
	case RV_REMW:
	case RV_REMUW:
		return RV_SC_DIV;

	case RV_LB:
	case RV_LH:
	case RV_LW:
	case RV_LD:
	case RV_LBU:
	case RV_LHU:
	case RV_LWU:
		return RV_SC_LOAD;

	case RV_SB:
	case RV_SH:
	case RV_SW:
	case RV_SD:
		return RV_SC_STORE;

	case RV_FLW:
	case RV_FLD:
		return RV_SC_FLOAD;

	case RV_FSW:
	case RV_FSD:
		return RV_SC_FSTORE;

	case RV_FADD_S:
	case RV_FADD_D:
	case RV_FSUB_S:
	case RV_FSUB_D:
	case RV_FMUL_S:
	case RV_FMUL_D:
		return RV_SC_FARITH;

	case RV_FDIV_S:
		return RV_SC_FDIV_S;

	case RV_FDIV_D:
		return RV_SC_FDIV_D;

	case RV_FMV_S:
	case RV_FMV_D:
	case RV_FNEG_S:
	case RV_FNEG_D:
	case RV_FMV_X_W:
	case RV_FMV_X_D:
	case RV_FMV_W_X:
	case RV_FMV_D_X:
		return RV_SC_FMOVE;

	case RV_FEQ_S:
	case RV_FEQ_D:
	case RV_FLT_S:
	case RV_FLT_D:
	case RV_FLE_S:
	case RV_FLE_D:
		return RV_SC_FCMP;

	case RV_FCVT_S_W:
	case RV_FCVT_S_WU:
	case RV_FCVT_S_L:
	case RV_FCVT_S_LU:
	case RV_FCVT_D_W:
	case RV_FCVT_D_WU:
	case RV_FCVT_D_L:
	case RV_FCVT_D_LU:
		return RV_SC_ITOF;

	case RV_FCVT_W_S:
	case RV_FCVT_WU_S:
	case RV_FCVT_L_S:
	case RV_FCVT_LU_S:
	case RV_FCVT_W_D:
	case RV_FCVT_WU_D:
	case RV_FCVT_L_D:
	case RV_FCVT_LU_D:
		return RV_SC_FTOI;

	case RV_FCVT_D_S:
		return RV_SC_FWIDEN;

	case RV_FCVT_S_D:
		return RV_SC_FNARROW;

	case RV_BCC:
		return RV_SC_BRANCH;

	default:
		break;
	}

	/* Succeeded: the model has no class for this instruction. */
	return RV_SC_LIMIT;
}

/*
 * Returns the registers an instruction of an allocated function reads and
 * writes, named or not, as one bit per physical register (bit 0 is x0, whose
 * bit is never set).
 */
void
rv_sched_regs(
	const struct cg_inst *inst,
	uint64_t *uses,
	uint64_t *defs)
{
	struct cg_operand_info info;
	const struct cg_operand *operand;
	unsigned position;

	/* Starts with empty sets. */
	*uses = 0;
	*defs = 0;

	/* Asks what the instruction does with its operands. */
	rv_operand_info(inst, &info);

	/* Sorts each operand's registers into the read and written sets. */
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		operand = &inst->op[position];

		/* A register operand is read, written, or both. */
		if (operand->kind == CG_OPD_REG) {
			if ((info.flags[position] & CG_USE) != 0)
				rv_sched_add_register(uses, operand->u.reg);

			if ((info.flags[position] & (CG_DEF | CG_EARLY_DEF)) != 0)
				rv_sched_add_register(defs, operand->u.reg);
		}

		/* The base and the index of a memory operand are always read. */
		if (operand->kind == CG_OPD_MEM) {
			rv_sched_add_register(uses, operand->u.mem.base);
			rv_sched_add_register(uses, operand->u.mem.index);
		}
	}

	/* Adds the registers the instruction touches without naming them. */
	rv_sched_add_list(uses, info.implicit_uses);
	rv_sched_add_list(defs, info.implicit_defs);
	rv_sched_add_list(defs, info.clobbers);

	/* x0 is a constant, so nothing depends on it. */
	*uses &= ~RV_SCHED_BIT(RV_ZERO);
	*defs &= ~RV_SCHED_BIT(RV_ZERO);
}

/*
 * Tells whether order is a valid order of the count instructions of one
 * region: each of 0 to count - 1 once, with every pair that depends on one
 * another left as it was, and no barrier among them: 1 or 0.  The pairs are
 * all compared, without the graph the order is chosen from.
 */
int
rv_sched_order_is_valid(
	const struct cg_inst *insts,
	uint32_t count,
	const uint32_t *order)
{
	uint32_t place[RV_SCHED_REGION_LIMIT];
	unsigned char seen[RV_SCHED_REGION_LIMIT];
	uint32_t first;
	uint32_t second;
	uint32_t position;
	int barrier;
	int depends;

	/* A region longer than the limit is not one this pass made. */
	if (count > RV_SCHED_REGION_LIMIT)
		return 0;

	/* Records the place each instruction goes to, refusing an order that leaves one out or takes one twice. */
	for (position = 0; position < count; position++)
		seen[position] = 0;

	/* Takes each instruction of the region once, at the place the order gives it. */
	for (position = 0; position < count; position++) {
		if (order[position] >= count)
			return 0;
		if (seen[order[position]] != 0)
			return 0;
		seen[order[position]] = 1;
		place[order[position]] = position;
	}

	/* Compares every pair: a pair that depends keeps its order, and a barrier may not be in a region. */
	for (first = 0; first < count; first++) {
		barrier = rv_sched_is_barrier(&insts[first]);
		if (barrier != 0)
			return 0;

		for (second = first + 1; second < count; second++) {
			depends = rv_sched_depend(&insts[first], &insts[second]);
			if (depends != 0 && place[first] > place[second])
				return 0;
		}
	}

	/* Succeeded: the order keeps every dependency. */
	return 1;
}

/*
 * Stops the compiler with an internal error when order is not a valid order
 * of the region.
 */
void
rv_sched_check(
	const struct cg_inst *insts,
	uint32_t count,
	const uint32_t *order)
{
	int valid;

	/* An order that breaks a dependency would change what the program does. */
	valid = rv_sched_order_is_valid(insts, count, order);
	if (valid == 0)
		zc_internal_error(__FILE__, __LINE__, "the order of a region breaks a dependency");
}

/* Adds one register of an allocated function to a set; CG_REG_NONE names none. */
static void
rv_sched_add_register(
	uint64_t *set,
	cg_reg reg)
{
	/* The operand names no register. */
	if (reg == CG_REG_NONE)
		return;

	/* A virtual register is left only before allocation. */
	if (reg >= RV_REG_LIMIT)
		zc_internal_error(__FILE__, __LINE__, "virtual register in the order of instructions");

	/* Adds the register. */
	*set |= RV_SCHED_BIT(reg);
}

/* Adds the registers of a CG_REG_NONE-terminated list to a set; a NULL list holds none. */
static void
rv_sched_add_list(
	uint64_t *set,
	const cg_reg *list)
{
	/* An instruction without a list touches nothing more. */
	if (list == NULL)
		return;

	/* Adds each register up to the terminator. */
	while (*list != CG_REG_NONE) {
		rv_sched_add_register(set, *list);
		list++;
	}
}

/* Tells whether an instruction accesses memory: a load, a store, or an address or an offset read from the GOT: 1 or 0. */
static int
rv_sched_is_memory(
	const struct cg_inst *inst)
{
	unsigned kind;

	/* An initial-exec TLS offset is loaded from the GOT, although the last instruction of it is an addition. */
	if (inst->opcode == RV_TLS_IE)
		return 1;

	/* The classes of the loads and stores; the address from the GOT is a load too. */
	kind = rv_sched_class(inst);
	if (kind == RV_SC_LOAD || kind == RV_SC_STORE)
		return 1;
	if (kind == RV_SC_FLOAD || kind == RV_SC_FSTORE)
		return 1;

	/* Succeeded: the instruction leaves memory alone. */
	return 0;
}

/* Tells whether second, which follows first, must stay after it: 1 or 0. */
static int
rv_sched_depend(
	const struct cg_inst *first,
	const struct cg_inst *second)
{
	uint64_t first_uses;
	uint64_t first_defs;
	uint64_t second_uses;
	uint64_t second_defs;
	int first_memory;
	int second_memory;

	/* Takes the registers each of the two reads and writes. */
	rv_sched_regs(first, &first_uses, &first_defs);
	rv_sched_regs(second, &second_uses, &second_defs);

	/* The second reads what the first writes. */
	if ((first_defs & second_uses) != 0)
		return 1;

	/* The second writes what the first reads. */
	if ((first_uses & second_defs) != 0)
		return 1;

	/* Both write the same register. */
	if ((first_defs & second_defs) != 0)
		return 1;

	/* No access to memory passes another. */
	first_memory = rv_sched_is_memory(first);
	second_memory = rv_sched_is_memory(second);
	if (first_memory != 0 && second_memory != 0)
		return 1;

	/* Succeeded: the two may be exchanged. */
	return 0;
}

/* Orders the count instructions of a block from start, a run between barriers. */
static void
rv_sched_region(
	struct cg_block *block,
	uint32_t start,
	uint32_t count)
{
	uint32_t order[RV_SCHED_REGION_LIMIT];
	uint32_t position;

	/* One instruction or none has only one order. */
	if (count < 2)
		return;

	/* Keeps the order of the region, checked as every chosen order is. */
	for (position = 0; position < count; position++)
		order[position] = position;

	rv_sched_check(cg_inst_at(block, start), count, order);
}
