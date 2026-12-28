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
 * The order of a region is judged by a model of how the CPU issues
 * instructions, fed with the rows of the CPU's table.  Each region starts with
 * nothing in flight.  For each machine instruction the model waits for the
 * registers it reads, for its class to be free and, for a class that does not
 * issue close to an access to memory, for the last of those; it lets the pair
 * of the table issue in one cycle; and it holds what follows an integer
 * instruction or a branch issued soon after an access to memory.  The cost of
 * an order is the cycle from which the instruction after it could issue, the
 * conditional branch that follows the region included.
 *
 * Three orders are built by list scheduling, each preferring something
 * different among the instructions that are ready: the smallest delay, the
 * earliest issue, or memory accesses first among those that delay little.  The
 * cheapest of them replaces the order of the region only when it is cheaper
 * than the order the selection made.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "cg/cg.h"
#include "riscv64/rv.h"

/* The bit of a physical register in a set of registers: x0 is bit 0. */
#define RV_SCHED_BIT(reg)	((uint64_t)1 << ((reg) - RV_X0))

/* The registers a set can hold: the integer and the floating point ones. */
#define RV_SCHED_REGISTERS	64U

/* The most machine instructions one instruction expands to: the steps that build a constant. */
#define RV_SCHED_STEP_LIMIT	8U

/* The cycle of a memory access that has not happened: long enough ago that nothing waits for it. */
#define RV_SCHED_NEVER		(-1000)

/* The orders list scheduling builds, each preferring something else among the ready instructions. */
enum rv_sched_mode {
	RV_SCHED_LEAST_DELAY,	/* the one that moves the next issue least */
	RV_SCHED_EARLIEST,	/* the one that issues first */
	RV_SCHED_MEMORY_FIRST,	/* a memory access among those that delay by one cycle at most */
	RV_SCHED_MODE_LIMIT
};

/*
 * One instruction of a region as the model and the choice of an order see it:
 * the registers, the machine instructions it expands to and its place in the
 * dependencies of the region.
 */
struct rv_sched_node {
	uint64_t uses;					/* registers read, one bit each */
	uint64_t defs;					/* registers written */
	uint64_t successors;				/* instructions of the region that must stay after this one, one bit each */
	unsigned char step[RV_SCHED_STEP_LIMIT];	/* class of each machine instruction it expands to */
	unsigned step_count;
	unsigned predecessor_count;			/* instructions of the region that must stay before this one */
	int is_memory;
	int height;					/* cycles of the longest chain of dependent instructions that starts here */
};

/*
 * What the model remembers of the machine instructions issued, apart from the
 * registers: small enough to be copied to try an instruction.  Every time is a
 * cycle counted from the start of a region.
 */
struct rv_sched_clock {
	int floor;				/* the earliest cycle the next instruction can issue */
	int previous;				/* the issue cycle of the last instruction */
	int last_memory;			/* the issue cycle of the last memory access */
	unsigned pair_class;			/* the class of the last instruction, RV_SC_LIMIT when none has issued */
	uint64_t pair_defs;			/* the registers the last instruction writes */
	int next[RV_SC_LIMIT];			/* the cycle from which the next instruction of each class can issue */
};

/* The model between two instructions of a region. */
struct rv_sched_state {
	struct rv_sched_clock clock;
	int ready[RV_SCHED_REGISTERS];		/* the cycle from which each register can be read */
};

static void rv_sched_describe(const struct cg_inst *inst, struct rv_sched_node *node);
static void rv_sched_link(const struct rv_tune *table, struct rv_sched_node *nodes, uint32_t count);
static unsigned rv_sched_latency(const struct rv_tune *table, const struct rv_sched_node *node);
static void rv_sched_start(struct rv_sched_state *state);
static int rv_sched_step(const struct rv_tune *table, struct rv_sched_clock *clock, unsigned kind, uint64_t touched, int operands, uint64_t defs, int may_follow);
static int rv_sched_issue(const struct rv_tune *table, const struct rv_sched_state *state, struct rv_sched_clock *clock, const struct rv_sched_node *node, int *result);
static void rv_sched_write(struct rv_sched_state *state, const struct rv_sched_node *node, int result);
static int rv_sched_is_chain(const struct rv_sched_node *nodes, uint32_t count);
static int rv_sched_is_cheapest(const struct rv_tune *table, const struct rv_sched_node *nodes, uint32_t count, const struct rv_sched_node *tail, int cost);
static int rv_sched_order_cost(const struct rv_tune *table, const struct rv_sched_node *nodes, const uint32_t *order, uint32_t count, const struct rv_sched_node *tail);
static int rv_sched_key_is_less(const int *key, const int *best);
static void rv_sched_list(const struct rv_tune *table, const struct rv_sched_node *nodes, uint32_t count, unsigned mode, uint32_t *order);
static unsigned rv_sched_next_member(uint64_t *set, unsigned index);
static int rv_sched_sets_depend(uint64_t first_uses, uint64_t first_defs, int first_memory, uint64_t second_uses, uint64_t second_defs, int second_memory);
static void rv_sched_add_register(uint64_t *set, cg_reg reg);
static void rv_sched_add_list(uint64_t *set, const cg_reg *list);
static int rv_sched_is_memory(const struct cg_inst *inst);
static void rv_sched_region(const struct rv_tune *table, struct cg_block *block, uint32_t start, uint32_t count);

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
				rv_sched_region(table, block, start, index - start);
				start = index;
			}

			/* A barrier ends the region before it, and the next one starts after it. */
			barrier = rv_sched_is_barrier(cg_inst_at(block, index));
			if (barrier != 0) {
				rv_sched_region(table, block, start, index - start);
				start = index + 1;
			}
		}

		/* The last region of the block ends with it. */
		rv_sched_region(table, block, start, count - start);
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
	uint64_t uses[RV_SCHED_REGION_LIMIT];
	uint64_t defs[RV_SCHED_REGION_LIMIT];
	int memory[RV_SCHED_REGION_LIMIT];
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

	/* A barrier may not be in a region; the registers and the memory use of each instruction are read once. */
	for (position = 0; position < count; position++) {
		barrier = rv_sched_is_barrier(&insts[position]);
		if (barrier != 0)
			return 0;

		rv_sched_regs(&insts[position], &uses[position], &defs[position]);
		memory[position] = rv_sched_is_memory(&insts[position]);
	}

	/* Compares every pair: a pair that depends keeps its order. */
	for (first = 0; first < count; first++) {
		for (second = first + 1; second < count; second++) {
			depends = rv_sched_sets_depend(uses[first], defs[first], memory[first], uses[second], defs[second], memory[second]);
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

/*
 * Returns the cycles the model of table takes for the count instructions of
 * one region issued in order, followed by the conditional branch branch (NULL
 * when none follows the region): the cycle from which what comes after could
 * issue.
 */
int
rv_sched_cost(
	const struct rv_tune *table,
	const struct cg_inst *insts,
	uint32_t count,
	const uint32_t *order,
	const struct cg_inst *branch)
{
	struct rv_sched_node nodes[RV_SCHED_REGION_LIMIT];
	struct rv_sched_node tail;
	const struct rv_sched_node *tail_node;
	uint32_t index;
	int cost;

	/* The arrays hold one region at most. */
	if (count > RV_SCHED_REGION_LIMIT)
		zc_internal_error(__FILE__, __LINE__, "region longer than the limit");

	/* Describes each instruction, and the branch that ends the block. */
	for (index = 0; index < count; index++)
		rv_sched_describe(&insts[index], &nodes[index]);

	tail_node = NULL;
	if (branch != NULL) {
		rv_sched_describe(branch, &tail);
		tail_node = &tail;
	}

	cost = rv_sched_order_cost(table, nodes, order, count, tail_node);
	return cost;
}

/*
 * Chooses the order of the count instructions of one region, followed by the
 * conditional branch branch (NULL when none follows), under the rules of
 * table, and writes it to order: order[i] is the instruction that comes i-th.
 * The order is the original one unless another is strictly cheaper.
 */
void
rv_sched_choose(
	const struct rv_tune *table,
	const struct cg_inst *insts,
	uint32_t count,
	const struct cg_inst *branch,
	uint32_t *order)
{
	struct rv_sched_node nodes[RV_SCHED_REGION_LIMIT];
	struct rv_sched_node tail;
	const struct rv_sched_node *tail_node;
	uint32_t candidate[RV_SCHED_REGION_LIMIT];
	uint32_t index;
	unsigned mode;
	int best;
	int chain;
	int cheapest;
	int cost;

	/* The arrays hold one region at most. */
	if (count > RV_SCHED_REGION_LIMIT)
		zc_internal_error(__FILE__, __LINE__, "region longer than the limit");

	/* The order stays as it is until a cheaper one is found. */
	for (index = 0; index < count; index++)
		order[index] = index;

	/* One instruction or none has only one order. */
	if (count < 2)
		return;

	/* Describes each instruction, the branch that ends the block, and what depends on what. */
	for (index = 0; index < count; index++)
		rv_sched_describe(&insts[index], &nodes[index]);

	tail_node = NULL;
	if (branch != NULL) {
		rv_sched_describe(branch, &tail);
		tail_node = &tail;
	}

	rv_sched_link(table, nodes, count);

	/* Instructions that each depend on the one before have only one order. */
	chain = rv_sched_is_chain(nodes, count);
	if (chain != 0)
		return;

	/* An original order that stalls nowhere cannot be beaten, so no other is built. */
	best = rv_sched_order_cost(table, nodes, order, count, tail_node);
	cheapest = rv_sched_is_cheapest(table, nodes, count, tail_node, best);
	if (cheapest != 0)
		return;

	/* Builds each order and keeps the cheapest; a tie keeps the one found before. */
	for (mode = 0; mode < RV_SCHED_MODE_LIMIT; mode++) {
		rv_sched_list(table, nodes, count, mode, candidate);
		cost = rv_sched_order_cost(table, nodes, candidate, count, tail_node);
		if (cost < best) {
			best = cost;
			for (index = 0; index < count; index++)
				order[index] = candidate[index];
		}
	}
}

/* Reads the registers, the expansion and the memory use of an instruction into a node. */
static void
rv_sched_describe(
	const struct cg_inst *inst,
	struct rv_sched_node *node)
{
	unsigned index;
	unsigned kind;

	/* The registers it reads and writes, and no dependencies yet. */
	rv_sched_regs(inst, &node->uses, &node->defs);
	node->successors = 0;
	node->predecessor_count = 0;
	node->height = 0;
	node->is_memory = rv_sched_is_memory(inst);

	/* Most instructions are one machine instruction. */
	kind = rv_sched_class(inst);
	node->step[0] = (unsigned char)kind;
	node->step_count = 1;

	/* A constant, an address and a thread-local offset are built in several. */
	switch (inst->opcode) {
	case RV_LI:
		node->step_count = rv_inst_length(inst) / 4U;
		for (index = 0; index < node->step_count; index++)
			node->step[index] = RV_SC_INT;
		break;

	case RV_LA:
		node->step_count = 2;
		node->step[0] = RV_SC_INT;
		node->step[1] = (unsigned char)kind;
		break;

	case RV_TLS_LE:
		node->step_count = 3;
		node->step[1] = RV_SC_INT;
		node->step[2] = RV_SC_INT;
		break;

	case RV_TLS_IE:
		node->step_count = 3;
		node->step[0] = RV_SC_INT;
		node->step[1] = RV_SC_LOAD;
		node->step[2] = RV_SC_INT;
		break;

	default:
		break;
	}
}

/*
 * Records which instructions of a region must stay after which, and the
 * height of each: its latency and the height of the longest chain of those
 * that depend on it.
 */
static void
rv_sched_link(
	const struct rv_tune *table,
	struct rv_sched_node *nodes,
	uint32_t count)
{
	uint32_t first;
	uint32_t second;
	int depends;
	int latency;
	int height;

	/* Compares every pair of the region once. */
	for (first = 0; first < count; first++) {
		for (second = first + 1; second < count; second++) {
			depends = rv_sched_sets_depend(nodes[first].uses, nodes[first].defs, nodes[first].is_memory,
						       nodes[second].uses, nodes[second].defs, nodes[second].is_memory);
			if (depends != 0) {
				nodes[first].successors |= (uint64_t)1 << second;
				nodes[second].predecessor_count++;
			}
		}
	}

	/* The height of an instruction is taken from the instructions after it, so the last comes first. */
	for (first = count; first > 0; first--) {
		height = 0;
		for (second = first; second < count; second++) {
			if ((nodes[first - 1].successors & ((uint64_t)1 << second)) == 0)
				continue;

			if (nodes[second].height > height)
				height = nodes[second].height;
		}

		latency = (int)rv_sched_latency(table, &nodes[first - 1]);
		nodes[first - 1].height = height + latency;
	}
}

/* Returns the cycles from the issue of an instruction until its result can be read. */
static unsigned
rv_sched_latency(
	const struct rv_tune *table,
	const struct rv_sched_node *node)
{
	const struct rv_class_timing *timing;
	unsigned index;
	unsigned cycles;

	/* The machine instructions of one instruction follow one another, each reading the one before. */
	cycles = 0;
	for (index = 0; index < node->step_count; index++) {
		timing = &table->timing[node->step[index]];

		/* A class without a result takes the time it keeps the pipeline. */
		if (timing->latency != 0)
			cycles += timing->latency;
		else
			cycles += timing->busy;
	}

	/* Succeeded: the latency of the whole instruction. */
	return cycles;
}

/* Empties the model: nothing is in flight. */
static void
rv_sched_start(
	struct rv_sched_state *state)
{
	unsigned index;

	/* The first instruction can issue at once and has nothing to pair with. */
	state->clock.floor = 0;
	state->clock.previous = -1;
	state->clock.last_memory = RV_SCHED_NEVER;
	state->clock.pair_class = RV_SC_LIMIT;
	state->clock.pair_defs = 0;

	/* Every register can be read and every class is free. */
	for (index = 0; index < RV_SC_LIMIT; index++)
		state->clock.next[index] = 0;
	for (index = 0; index < RV_SCHED_REGISTERS; index++)
		state->ready[index] = 0;
}

/*
 * Issues one machine instruction of class kind in the model and returns the
 * cycle it issues at.  touched holds the registers it reads and writes and
 * operands the cycle from which those it reads can be read; may_follow says it
 * can issue in the same cycle as the one before it.
 */
static int
rv_sched_step(
	const struct rv_tune *table,
	struct rv_sched_clock *clock,
	unsigned kind,
	uint64_t touched,
	int operands,
	uint64_t defs,
	int may_follow)
{
	const struct rv_class_timing *timing;
	int cycle;

	/* The registers it reads, its class and, for some classes, the last memory access hold it back. */
	timing = &table->timing[kind];
	cycle = clock->floor;
	if (operands > cycle)
		cycle = operands;
	if (timing->repeat != 0 && clock->next[kind] > cycle)
		cycle = clock->next[kind];
	if (timing->waits_memory != 0 && clock->last_memory + (int)table->memory_wait > cycle)
		cycle = clock->last_memory + (int)table->memory_wait;

	/* A pair of the table issues with the older one, when the younger neither reads nor writes its result and can read its own operands by then. */
	if (may_follow != 0 &&
	    clock->pair_class < RV_SC_LIMIT &&
	    table->pair[clock->pair_class][kind] != 0 &&
	    (touched & clock->pair_defs) == 0 &&
	    operands <= clock->previous) {
		cycle = clock->previous;
	}

	if (cycle + (int)timing->busy > clock->floor)
		clock->floor = cycle + (int)timing->busy;

	/* An integer instruction or a branch issued soon after a memory access lets nothing pass before it. */
	if (kind == RV_SC_INT || kind == RV_SC_BRANCH) {
		if (cycle - clock->last_memory < (int)table->memory_hold &&
		    clock->last_memory + (int)table->memory_hold > clock->floor) {
			clock->floor = clock->last_memory + (int)table->memory_hold;
		}
	}

	/* Records the memory access and the class that was used. */
	if (kind == RV_SC_LOAD || kind == RV_SC_STORE || kind == RV_SC_FLOAD || kind == RV_SC_FSTORE)
		clock->last_memory = cycle;
	if (timing->repeat != 0)
		clock->next[kind] = cycle + (int)timing->repeat;

	clock->previous = cycle;
	clock->pair_class = kind;
	clock->pair_defs = defs;
	return cycle;
}

/*
 * Issues the machine instructions of one instruction in clock, reading the
 * registers of state, which it leaves as it is.  Returns the cycle the first
 * issues at and, in result, the cycle from which the registers it writes can
 * be read.
 */
static int
rv_sched_issue(
	const struct rv_tune *table,
	const struct rv_sched_state *state,
	struct rv_sched_clock *clock,
	const struct rv_sched_node *node,
	int *result)
{
	uint64_t uses;
	uint64_t rest;
	unsigned index;
	unsigned reg;
	int may_follow;
	int operands;
	int first;
	int cycle;

	/* The cycle from which the registers it reads can be read. */
	operands = 0;
	reg = 0;
	for (rest = node->uses; rest != 0; rest >>= 1) {
		reg = rv_sched_next_member(&rest, reg);
		if (state->ready[reg] > operands)
			operands = state->ready[reg];
		reg++;
	}

	/* Only an instruction of one machine instruction can be the younger of a pair. */
	may_follow = 0;
	if (node->step_count == 1)
		may_follow = 1;

	/* The first step reads the instruction's operands, each later one the register the step before it wrote. */
	first = 0;
	uses = node->uses;
	*result = 0;
	for (index = 0; index < node->step_count; index++) {
		cycle = rv_sched_step(table, clock, node->step[index], uses | node->defs, operands, node->defs, may_follow);
		if (index == 0)
			first = cycle;

		*result = cycle + (int)table->timing[node->step[index]].latency;
		uses = node->defs;
		operands = 0;
		if (node->defs != 0)
			operands = *result;
	}

	/* Succeeded: the cycle the instruction started at. */
	return first;
}

/* Records that the registers an instruction writes can be read from cycle result. */
static void
rv_sched_write(
	struct rv_sched_state *state,
	const struct rv_sched_node *node,
	int result)
{
	uint64_t rest;
	unsigned reg;

	reg = 0;
	for (rest = node->defs; rest != 0; rest >>= 1) {
		reg = rv_sched_next_member(&rest, reg);
		state->ready[reg] = result;
		reg++;
	}
}

/* Tells whether every instruction of a region depends on the one before it: 1 or 0. */
static int
rv_sched_is_chain(
	const struct rv_sched_node *nodes,
	uint32_t count)
{
	uint32_t index;

	/* One pair that may be exchanged is enough for another order. */
	for (index = 1; index < count; index++) {
		if ((nodes[index - 1].successors & ((uint64_t)1 << index)) == 0)
			return 0;
	}

	/* Succeeded: the region is one chain. */
	return 1;
}

/*
 * Tells whether no order of a region can cost less than cost, because it is no
 * more than the cycles the machine instructions keep the pipeline, less the
 * most that pairs can hide: 1 or 0.
 */
static int
rv_sched_is_cheapest(
	const struct rv_tune *table,
	const struct rv_sched_node *nodes,
	uint32_t count,
	const struct rv_sched_node *tail,
	int cost)
{
	const struct rv_sched_node *node;
	uint32_t position;
	unsigned index;
	unsigned kind;
	unsigned other;
	unsigned older;
	unsigned younger;
	unsigned hidden;
	int busy;
	int is_older;
	int is_younger;

	/* Sums the busy time of every machine instruction, the branch's too. */
	busy = 0;
	for (position = 0; position <= count; position++) {
		if (position < count)
			node = &nodes[position];
		else
			node = tail;
		if (node == NULL)
			continue;

		for (index = 0; index < node->step_count; index++)
			busy += (int)table->timing[node->step[index]].busy;
	}

	/* A cost above the whole busy time is not the cheapest, whatever pairs. */
	if (cost > busy)
		return 0;

	/* Counts the machine instructions that can be either half of a pair. */
	older = 0;
	younger = 0;
	hidden = 0;
	for (position = 0; position <= count; position++) {
		if (position < count)
			node = &nodes[position];
		else
			node = tail;
		if (node == NULL)
			continue;

		for (index = 0; index < node->step_count; index++) {
			kind = node->step[index];

			/* The classes the table pairs this one with. */
			is_older = 0;
			is_younger = 0;
			for (other = 0; other < RV_SC_LIMIT; other++) {
				if (table->pair[kind][other] != 0)
					is_older = 1;
				if (table->pair[other][kind] != 0)
					is_younger = 1;
			}

			if (is_older != 0)
				older++;
			if (is_younger != 0) {
				younger++;
				if (table->timing[kind].busy > hidden)
					hidden = table->timing[kind].busy;
			}
		}
	}

	/* Each pair hides at most the busy time of its younger half, and there are no more pairs than either half allows. */
	if (younger > older)
		younger = older;
	busy -= (int)(younger * hidden);
	if (cost <= busy)
		return 1;

	/* Succeeded: a cheaper order may exist. */
	return 0;
}

/* Returns the cost of a region issued in order, with the branch tail after it (NULL when none). */
static int
rv_sched_order_cost(
	const struct rv_tune *table,
	const struct rv_sched_node *nodes,
	const uint32_t *order,
	uint32_t count,
	const struct rv_sched_node *tail)
{
	struct rv_sched_state state;
	const struct rv_sched_node *node;
	uint32_t position;
	int result;

	/* Issues the instructions in order into an empty model. */
	rv_sched_start(&state);
	for (position = 0; position < count; position++) {
		node = &nodes[order[position]];
		rv_sched_issue(table, &state, &state.clock, node, &result);
		rv_sched_write(&state, node, result);
	}

	if (tail != NULL)
		rv_sched_issue(table, &state, &state.clock, tail, &result);

	/* Succeeded: the cycle from which what follows could issue. */
	return state.clock.floor;
}

/* Tells whether the three-part key of one candidate is smaller than that of another: 1 or 0. */
static int
rv_sched_key_is_less(
	const int *key,
	const int *best)
{
	unsigned part;

	/* The first part that differs decides. */
	for (part = 0; part < 3; part++) {
		if (key[part] < best[part])
			return 1;
		if (key[part] > best[part])
			return 0;
	}

	/* Succeeded: equal keys, so the earlier candidate stays. */
	return 0;
}

/*
 * Builds an order of a region: the instructions whose predecessors have all
 * been taken are compared by the key of mode, and the smallest is taken next.
 * Equal keys keep the original order.
 */
static void
rv_sched_list(
	const struct rv_tune *table,
	const struct rv_sched_node *nodes,
	uint32_t count,
	unsigned mode,
	uint32_t *order)
{
	struct rv_sched_state state;
	struct rv_sched_clock trial;
	struct rv_sched_clock chosen;
	unsigned waiting[RV_SCHED_REGION_LIMIT];
	int key[3];
	int best_key[3];
	uint64_t available;
	uint64_t rest;
	uint32_t position;
	uint32_t index;
	uint32_t best;
	int result;
	int chosen_result;
	int cycle;
	int delay;

	/* Every instruction waits for its predecessors; those without any are available. */
	rv_sched_start(&state);
	chosen = state.clock;
	chosen_result = 0;
	available = 0;
	for (index = 0; index < count; index++) {
		waiting[index] = nodes[index].predecessor_count;
		if (waiting[index] == 0)
			available |= (uint64_t)1 << index;
	}

	/* Takes one available instruction for each place. */
	for (position = 0; position < count; position++) {
		/* The dependencies run from lower to higher indexes, so one is always available. */
		if (available == 0)
			zc_internal_error(__FILE__, __LINE__, "no instruction of a region is ready");

		/* A single available instruction is taken without comparing. */
		best = count;
		rest = available;
		if ((available & (available - 1)) == 0) {
			best = rv_sched_next_member(&rest, 0);
			chosen = state.clock;
			rv_sched_issue(table, &state, &chosen, &nodes[best], &chosen_result);
			rest = 0;
		}

		/* Otherwise each available instruction is tried after what has been taken. */
		index = 0;
		for (; rest != 0; rest >>= 1) {
			index = rv_sched_next_member(&rest, index);
			trial = state.clock;
			cycle = rv_sched_issue(table, &state, &trial, &nodes[index], &result);
			delay = trial.floor - state.clock.floor;

			/* What the order prefers, then the longest chain that starts here. */
			key[1] = -nodes[index].height;
			key[2] = 0;
			switch (mode) {
			case RV_SCHED_LEAST_DELAY:
				key[0] = delay;
				break;

			case RV_SCHED_EARLIEST:
				key[0] = cycle;
				break;

			default:
				key[0] = 0;
				if (delay > 1)
					key[0] = delay - 1;
				key[1] = 1;
				if (nodes[index].is_memory != 0)
					key[1] = 0;
				key[2] = -nodes[index].height;
				break;
			}

			if (best == count || rv_sched_key_is_less(key, best_key) != 0) {
				best = index;
				chosen = trial;
				chosen_result = result;
				best_key[0] = key[0];
				best_key[1] = key[1];
				best_key[2] = key[2];
			}

			index++;
		}

		/* Takes it, and makes available those that waited only for it. */
		order[position] = best;
		state.clock = chosen;
		rv_sched_write(&state, &nodes[best], chosen_result);
		available &= ~((uint64_t)1 << best);
		index = 0;
		for (rest = nodes[best].successors; rest != 0; rest >>= 1) {
			index = rv_sched_next_member(&rest, index);
			waiting[index]--;
			if (waiting[index] == 0)
				available |= (uint64_t)1 << index;
			index++;
		}
	}
}

/*
 * Moves *set, whose lowest bit stands for member index (a register, or an
 * instruction of a region), down to its next member and returns that member;
 * *set is not zero.
 */
static unsigned
rv_sched_next_member(
	uint64_t *set,
	unsigned index)
{
	/* A byte without a member is skipped whole. */
	while ((*set & 0xffU) == 0) {
		*set >>= 8;
		index += 8;
	}

	/* The members within a byte are found one bit at a time. */
	while ((*set & 1U) == 0) {
		*set >>= 1;
		index++;
	}

	/* Succeeded: the member of the lowest bit that is set. */
	return index;
}

/*
 * Tells whether an instruction that follows another must stay after it, given
 * the registers and the memory use of both: 1 or 0.
 */
static int
rv_sched_sets_depend(
	uint64_t first_uses,
	uint64_t first_defs,
	int first_memory,
	uint64_t second_uses,
	uint64_t second_defs,
	int second_memory)
{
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
	if (first_memory != 0 && second_memory != 0)
		return 1;

	/* Succeeded: the two may be exchanged. */
	return 0;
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

/* Orders the count instructions of a block from start, a run between barriers. */
static void
rv_sched_region(
	const struct rv_tune *table,
	struct cg_block *block,
	uint32_t start,
	uint32_t count)
{
	struct cg_inst moved[RV_SCHED_REGION_LIMIT];
	uint32_t order[RV_SCHED_REGION_LIMIT];
	const struct cg_inst *branch;
	const struct cg_inst *next;
	uint32_t position;

	/* One instruction or none has only one order. */
	if (count < 2)
		return;

	/* A conditional branch right after the region waits for its operands, so it counts in the cost. */
	branch = NULL;
	if (start + count < cg_inst_count(block)) {
		next = cg_inst_at(block, start + count);
		if (next->opcode == RV_BCC)
			branch = next;
	}

	/* Chooses the order; the original one needs nothing more. */
	rv_sched_choose(table, cg_inst_at(block, start), count, branch, order);
	for (position = 0; position < count; position++) {
		if (order[position] != position)
			break;
	}

	if (position == count)
		return;

	/* Checks the new order against the dependencies before using it. */
	rv_sched_check(cg_inst_at(block, start), count, order);

	/* Moves the instructions into the chosen order. */
	for (position = 0; position < count; position++)
		moved[position] = *cg_inst_at(block, start + order[position]);
	for (position = 0; position < count; position++)
		*cg_inst_at(block, start + position) = moved[position];
}
