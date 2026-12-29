/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test machine of target-independent code generation: its operation
 * table, its lowering of a small IR subset, its MIR interpreter and its
 * random MIR generator.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "tests/unit/cg_fake.h"

/*
 * The sizes and addresses of the test machine's memory: a flat byte array,
 * the slots of a function that is not laid out yet at SLOT_BASE, and the
 * frame the base register 7 points to once it is laid out.
 */
#define FAKE_MEMORY_SIZE	65536U
#define FAKE_SLOT_BASE		4096U
#define FAKE_FRAME_BASE		32768U

/*
 * The most instructions a run executes before it is given up as endless.
 */
#define FAKE_STEP_LIMIT		400000UL

/*
 * The registers the test machine names: the argument and result registers,
 * the callee-saved ones, the scratch ones, the frame base and the stack
 * pointer.
 */
#define FAKE_REG_ARG0		1U
#define FAKE_REG_ARG1		2U
#define FAKE_REG_FRAME		7U

/*
 * The registers a call destroys, the ones it reads and the one it writes:
 * the lists end with the no-register value.
 */
static const cg_reg fake_call_clobbers[] = { 1, 2, CG_REG_NONE };
static const cg_reg fake_call_uses[] = { 1, 2, CG_REG_NONE };
static const cg_reg fake_call_defs[] = { 1, CG_REG_NONE };
static const cg_reg fake_ret_uses[] = { 1, CG_REG_NONE };

/*
 * The state of one lowering: the function being made, the IR function it
 * reads, the machine register made for each IR register and which IR
 * registers hold the address of a slot (the machine reaches memory through
 * slots only).
 */
struct fake_lowering {
	struct cg_func *out;
	const struct ir_module *module;
	const struct ir_func *func;
	struct zc_diag *diag;
	cg_reg *regs;
	uint32_t *slot_of;
	const struct zc_loc *loc;
	int failed;
};

/*
 * The state of one run of the test machine: the register file, the memory,
 * the generator of the garbage a call leaves behind and the slot addresses.
 */
struct fake_run {
	int64_t *regs;
	uint32_t reg_count;
	unsigned char *memory;
	uint64_t random;
	uint32_t *slot_address;
};

static int fake_lower_function(struct cg_func *out, const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);
static void fake_operand_info(const struct cg_inst *inst, struct cg_operand_info *info);
static void fake_successors(const struct cg_inst *terminator, struct zc_vec *succs);
static void fake_spill_code(struct cg_func *func, struct zc_vec *insts, cg_reg reg, unsigned reg_class, int32_t slot, int is_load);
static void fake_finish_frame(struct cg_func *func);
static void fake_emit_body(const struct cg_func *func, const struct ir_module *module, struct zc_buf *out);
static const char *fake_register_name(cg_reg reg, unsigned size);
static uint64_t fake_random_next(uint64_t *state);
static cg_reg lowering_reg(struct fake_lowering *lowering, ir_vreg vreg);
static cg_reg lowering_operand(struct fake_lowering *lowering, struct cg_block *block, const struct ir_operand *operand);
static void lowering_fail(struct fake_lowering *lowering, const struct ir_inst *inst, const char *text);
static void lower_instruction(struct fake_lowering *lowering, struct cg_block *block, const struct ir_inst *inst);
static void lower_call(struct fake_lowering *lowering, struct cg_block *block, const struct ir_inst *inst);
static void emit_operand(const struct cg_operand *operand, const struct ir_module *module, uint32_t func_symbol, struct zc_buf *out);
static int run_address(const struct fake_run *run, const struct cg_operand *operand, uint64_t *address);
static int run_value(const struct fake_run *run, const struct cg_operand *operand, int64_t *value);

/* The registers allocation may use, in preference order: 1, 2 caller-saved, 3, 4 callee-saved. */
static const cg_reg fake_allocatable[] = {
	1, 2, 3, 4, CG_REG_NONE
};

/* The two spill scratch registers. */
static const cg_reg fake_scratch[] = {
	5, 6, CG_REG_NONE
};

/* The one register class of the test machine; 3 and 4 are callee-saved. */
static const struct cg_reg_class fake_classes[1] = {
	{ "gpr", 8, fake_allocatable, fake_scratch, (1U << 3) | (1U << 4) }
};

/* The code generator of the test machine.  It has no target of its own. */
const struct cg_target_ops cg_fake_ops = {
	&zc_target_x86_64,
	1,
	fake_classes,
	fake_lower_function,
	fake_operand_info,
	fake_successors,
	fake_spill_code,
	fake_finish_frame,
	fake_emit_body,
	fake_register_name,
	NULL,
	NULL
};

/*
 * Appends a FAKE_LEA instruction computing memory's effective address into reg.
 */
void
cg_fake_address_code(
	struct cg_func *func,
	struct zc_vec *insts,
	cg_reg reg,
	const struct cg_operand *memory)
{
	struct cg_inst *inst;

	ZC_UNUSED_PARAMETER(func);

	/* Computes memory's effective address into reg. */
	inst = zc_vec_push(insts);
	inst->opcode = FAKE_LEA;
	inst->operand_count = 2;
	inst->op[0] = cg_opd_reg(reg, 8);
	inst->op[1] = *memory;
	inst->op[1].size = 8;
}

/*
 * Runs a machine function before or after allocation with args in registers 1 and 2 and collects the FAKE_OUT values.
 *
 * Memory is one flat array.  A slot that is not laid out yet lives at its
 * own place; once laid out, the frame register points at the frame.
 */
int
cg_fake_run(
	const struct cg_func *func,
	const int64_t *args,
	unsigned arg_count,
	int64_t *outputs,
	unsigned *output_count,
	unsigned output_limit)
{
	struct fake_run run;
	const struct cg_block *block;
	const struct cg_inst *inst;
	struct cg_operand_info info;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t slot_number;
	uint32_t slot_end;
	uint32_t address_next;
	unsigned long steps;
	unsigned produced;
	int64_t first;
	int64_t second;
	int64_t result;
	uint64_t address;
	unsigned long clobber_number;
	int status;
	int finished;
	int taken;
	size_t value_number;

	/* Prepares the registers and the memory. */
	run.reg_count = CG_VREG_BASE + func->vreg_count;
	run.regs = zc_xcalloc(run.reg_count, sizeof(int64_t));
	run.memory = zc_xcalloc(FAKE_MEMORY_SIZE, 1);
	run.random = ((uint64_t)0x9e3779b9UL << 32) | (uint64_t)0x7f4a7c15UL;
	run.slot_address = zc_xcalloc((size_t)cg_slot_count(func) + 1, sizeof(uint32_t));
	status = 0;
	finished = 0;
	produced = 0;
	steps = 0;

	/* The arguments arrive in registers 1 and 2, and the frame register points at the frame. */
	if (arg_count > 0)
		run.regs[FAKE_REG_ARG0] = args[0];

	if (arg_count > 1)
		run.regs[FAKE_REG_ARG1] = args[1];

	run.regs[FAKE_REG_FRAME] = (int64_t)FAKE_FRAME_BASE;

	/* Places the slots that are not laid out yet one after another, 8 bytes apart at least. */
	address_next = FAKE_SLOT_BASE;
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		run.slot_address[slot_number] = address_next;
		slot_end = (uint32_t)((cg_slot_at(func, slot_number)->size + 15) & ~(uint64_t)7);
		address_next += slot_end;
		if (address_next >= FAKE_FRAME_BASE)
			status = -1;
	}

	/* Executes from the first instruction of the first block until a return, a fault or the step limit. */
	block_number = 0;
	inst_number = 0;
	while (status == 0 && !finished) {
		steps++;
		if (steps > FAKE_STEP_LIMIT) {
			status = -1;
			break;
		}

		/* Falling off the end of a block or into a block that does not exist is a fault. */
		if (block_number >= cg_block_count(func)) {
			status = -1;
			break;
		}

		block = cg_block_at(func, block_number);
		if (inst_number >= cg_inst_count(block)) {
			status = -1;
			break;
		}

		inst = cg_inst_at(block, inst_number);
		memset(&info, 0, sizeof(info));
		fake_operand_info(inst, &info);

		/* Executes the instruction. */
		switch ((enum cg_fake_op)inst->opcode) {
		case FAKE_MOV:
			status = run_value(&run, &inst->op[1], &first);
			if (status == 0)
				run.regs[inst->op[0].u.reg] = first;
			inst_number++;
			break;

		case FAKE_LI:
			run.regs[inst->op[0].u.reg] = inst->op[1].u.imm;
			inst_number++;
			break;

		case FAKE_ADD:
		case FAKE_SUB:
		case FAKE_MUL:
		case FAKE_ADDT:
			/* The arithmetic wraps, so it is done on unsigned values. */
			status = run_value(&run, &inst->op[1], &first);
			if (status == 0)
				status = run_value(&run, &inst->op[2], &second);

			if (status == 0) {
				if (inst->opcode == FAKE_SUB)
					result = (int64_t)((uint64_t)first - (uint64_t)second);
				else if (inst->opcode == FAKE_MUL)
					result = (int64_t)((uint64_t)first * (uint64_t)second);
				else
					result = (int64_t)((uint64_t)first + (uint64_t)second);

				run.regs[inst->op[0].u.reg] = result;
			}

			inst_number++;
			break;

		case FAKE_LD:
			status = run_address(&run, &inst->op[1], &address);
			if (status == 0) {
				result = 0;
				for (value_number = 8;
				     value_number > 0;
				     value_number--)
					result = (int64_t)(((uint64_t)result << 8) | run.memory[address + value_number - 1]);

				run.regs[inst->op[0].u.reg] = result;
			}

			inst_number++;
			break;

		case FAKE_ST:
			status = run_address(&run, &inst->op[0], &address);
			if (status == 0)
				status = run_value(&run, &inst->op[1], &first);

			if (status == 0) {
				for (value_number = 0;
				     value_number < 8;
				     value_number++)
					run.memory[address + value_number] = (unsigned char)(((uint64_t)first >> (8 * value_number)) & 0xffU);
			}

			inst_number++;
			break;

		case FAKE_LEA:
			status = run_address(&run, &inst->op[1], &address);
			if (status == 0)
				run.regs[inst->op[0].u.reg] = (int64_t)address;
			inst_number++;
			break;

		case FAKE_CALL:
			/* The callee's result is a function of the two argument registers; then the clobbered registers hold garbage and the result register the result. */
			first = run.regs[FAKE_REG_ARG0];
			second = run.regs[FAKE_REG_ARG1];
			result = (int64_t)((uint64_t)first * 31U + (uint64_t)second + 7U);
			for (clobber_number = 0;
			     info.clobbers != NULL && info.clobbers[clobber_number] != CG_REG_NONE;
			     clobber_number++)
				run.regs[info.clobbers[clobber_number]] = (int64_t)fake_random_next(&run.random);

			run.regs[FAKE_REG_ARG0] = result;
			inst_number++;
			break;

		case FAKE_JNZ:
			status = run_value(&run, &inst->op[0], &first);
			taken = (first != 0);
			if (status == 0 && taken) {
				block_number = inst->op[1].u.block;
				inst_number = 0;
			} else {
				inst_number++;
			}
			break;

		case FAKE_BR:
			block_number = inst->op[0].u.block;
			inst_number = 0;
			break;

		case FAKE_CBR:
			status = run_value(&run, &inst->op[0], &first);
			if (first != 0)
				block_number = inst->op[1].u.block;
			else
				block_number = inst->op[2].u.block;

			inst_number = 0;
			break;

		case FAKE_RET:
			finished = 1;
			break;

		case FAKE_OUT:
			status = run_value(&run, &inst->op[0], &first);
			if (status == 0 && produced >= output_limit)
				status = -1;

			if (status == 0) {
				outputs[produced] = first;
				produced++;
			}

			inst_number++;
			break;

		default:
			status = -1;
			break;
		}
	}

	/* Reports what the run printed. */
	*output_count = produced;

	/* Releases the machine's state. */
	free(run.regs);
	free(run.memory);
	free(run.slot_address);

	/* Reports whether the run ended in a return. */
	if (status != 0)
		return -1;

	/* Succeeded: the run returned. */
	return 0;
}

/*
 * Fills func with random MIR from seed: 1 to 6 blocks, 1 to 40 virtual registers, size instructions, loops bounded by counters.
 *
 * Every data register is set in the entry block before anything reads it, so
 * a run does not depend on what a register held before.  A loop is a block
 * that counts its own visits in a register of its own, jumps back to an
 * earlier block while the count is below a small limit, and falls through to
 * a block that sets the counter to zero again; no loop can run forever.
 */
void
cg_fake_random_func(
	struct cg_func *func,
	uint64_t seed,
	unsigned size)
{
	uint64_t state;
	unsigned block_count;
	unsigned data_count;
	unsigned block_number;
	unsigned data_number;
	unsigned op_number;
	unsigned remaining;
	unsigned share;
	unsigned kind;
	unsigned slot_number;
	cg_reg *data;
	cg_reg *counters;
	unsigned *loop_header;
	unsigned *loop_limit;
	cg_reg counter;
	cg_reg first;
	cg_reg second;
	cg_reg third;
	cg_reg step;
	cg_reg limit;
	struct cg_block *block;
	struct cg_inst *inst;
	unsigned target;
	int is_loop;

	/* Mixes the seed so that small seeds give different streams. */
	state = seed * (((uint64_t)0x2545f491UL << 32) | (uint64_t)0x4f6cdd1dUL);
	state += ((uint64_t)0x9e3779b9UL << 32) | (uint64_t)0x7f4a7c15UL;
	if (state == 0)
		state = 1;

	fake_random_next(&state);
	fake_random_next(&state);

	/* Chooses the shape: 1 to 6 blocks and 1 to 40 data registers. */
	block_count = 1 + (unsigned)(fake_random_next(&state) % 6);
	data_count = 1 + (unsigned)(fake_random_next(&state) % 40);
	data = zc_xcalloc(data_count, sizeof(cg_reg));
	counters = zc_xcalloc(block_count, sizeof(cg_reg));
	loop_header = zc_xcalloc(block_count, sizeof(unsigned));
	loop_limit = zc_xcalloc(block_count, sizeof(unsigned));

	/* Makes the blocks, the registers and three slots of 16 bytes. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		cg_block_new(func);

	for (data_number = 0;
	     data_number < data_count;
	     data_number++)
		data[data_number] = cg_vreg_new(func, 0);

	for (slot_number = 0;
	     slot_number < 3;
	     slot_number++)
		cg_slot_new(func, 16, 8);

	/* Chooses which blocks end a loop: not the entry block, which must run once, and not the last block, which returns. */
	for (block_number = 1;
	     block_number + 1 < block_count;
	     block_number++) {
		if (fake_random_next(&state) % 3 != 0)
			continue;

		counters[block_number] = cg_vreg_new(func, 0);
		loop_header[block_number] = 1 + (unsigned)(fake_random_next(&state) % block_number);
		loop_limit[block_number] = 1 + (unsigned)(fake_random_next(&state) % 3);
	}

	/* The entry block takes the two arguments and sets every other register and every counter. */
	block = cg_block_at(func, 0);
	inst = cg_append(block, FAKE_MOV, 2, NULL);
	inst->op[0] = cg_opd_reg(data[0], 8);
	inst->op[1] = cg_opd_reg(FAKE_REG_ARG0, 8);
	if (data_count > 1) {
		inst = cg_append(block, FAKE_MOV, 2, NULL);
		inst->op[0] = cg_opd_reg(data[1], 8);
		inst->op[1] = cg_opd_reg(FAKE_REG_ARG1, 8);
	}

	for (data_number = 2;
	     data_number < data_count;
	     data_number++) {
		inst = cg_append(block, FAKE_LI, 2, NULL);
		inst->op[0] = cg_opd_reg(data[data_number], 8);
		inst->op[1] = cg_opd_imm((int64_t)(fake_random_next(&state) % 201) - 100, 8);
	}

	for (block_number = 1;
	     block_number < block_count;
	     block_number++) {
		if (counters[block_number] == CG_REG_NONE)
			continue;

		inst = cg_append(block, FAKE_LI, 2, NULL);
		inst->op[0] = cg_opd_reg(counters[block_number], 8);
		inst->op[1] = cg_opd_imm(0, 8);
	}

	/* Fills the blocks with random instructions, the instructions of each block ending in its terminators. */
	remaining = size;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = cg_block_at(func, block_number);

		/* The block after a loop block sets that loop's counter to zero again. */
		if (block_number > 0 && counters[block_number - 1] != CG_REG_NONE) {
			inst = cg_append(block, FAKE_LI, 2, NULL);
			inst->op[0] = cg_opd_reg(counters[block_number - 1], 8);
			inst->op[1] = cg_opd_imm(0, 8);
		}

		/* Divides the remaining instructions among the remaining blocks. */
		share = remaining / (block_count - block_number);
		if (block_number + 1 < block_count && share > 0)
			share = (unsigned)(fake_random_next(&state) % (2 * share + 1));

		remaining -= share;

		for (op_number = 0;
		     op_number < share;
		     op_number++) {
			kind = (unsigned)(fake_random_next(&state) % 12);
			first = data[fake_random_next(&state) % data_count];
			second = data[fake_random_next(&state) % data_count];
			third = data[fake_random_next(&state) % data_count];

			switch (kind) {
			case 0:
			case 1:
			case 2:
			case 3:
				/* A three-address operation on any registers, the result possibly one of its operands. */
				inst = cg_append(block, FAKE_ADD + (uint32_t)(kind % 3), 3, NULL);
				inst->op[0] = cg_opd_reg(first, 8);
				inst->op[1] = cg_opd_reg(second, 8);
				inst->op[2] = cg_opd_reg(third, 8);
				break;

			case 4:
				/* A two-address operation: the result and the first operand are one register. */
				inst = cg_append(block, FAKE_ADDT, 3, NULL);
				inst->op[0] = cg_opd_reg(first, 8);
				inst->op[1] = cg_opd_reg(first, 8);
				inst->op[2] = cg_opd_reg(second, 8);
				break;

			case 5:
				/* A copy. */
				inst = cg_append(block, FAKE_MOV, 2, NULL);
				inst->op[0] = cg_opd_reg(first, 8);
				inst->op[1] = cg_opd_reg(second, 8);
				break;

			case 6:
				/* A constant. */
				inst = cg_append(block, FAKE_LI, 2, NULL);
				inst->op[0] = cg_opd_reg(first, 8);
				inst->op[1] = cg_opd_imm((int64_t)(fake_random_next(&state) % 101) - 50, 8);
				break;

			case 7:
				/* A load from one of the slots. */
				inst = cg_append(block, FAKE_LD, 2, NULL);
				inst->op[0] = cg_opd_reg(first, 8);
				inst->op[1] = cg_opd_slot((uint32_t)(fake_random_next(&state) % 3), 8 * (int64_t)(fake_random_next(&state) % 2), 8);
				break;

			case 8:
				/* A store to one of the slots. */
				inst = cg_append(block, FAKE_ST, 2, NULL);
				inst->op[0] = cg_opd_slot((uint32_t)(fake_random_next(&state) % 3), 8 * (int64_t)(fake_random_next(&state) % 2), 8);
				inst->op[1] = cg_opd_reg(first, 8);
				break;

			case 9:
				/* A value goes to the output. */
				inst = cg_append(block, FAKE_OUT, 1, NULL);
				inst->op[0] = cg_opd_reg(first, 8);
				break;

			default:
				/* A call: two arguments in the argument registers, the result copied out of register 1. */
				inst = cg_append(block, FAKE_MOV, 2, NULL);
				inst->op[0] = cg_opd_reg(FAKE_REG_ARG0, 8);
				inst->op[1] = cg_opd_reg(first, 8);
				inst = cg_append(block, FAKE_MOV, 2, NULL);
				inst->op[0] = cg_opd_reg(FAKE_REG_ARG1, 8);
				inst->op[1] = cg_opd_reg(second, 8);
				inst = cg_append(block, FAKE_CALL, 1, NULL);
				inst->op[0] = cg_opd_sym(1, 0, CG_REF_CALL);
				inst = cg_append(block, FAKE_MOV, 2, NULL);
				inst->op[0] = cg_opd_reg(third, 8);
				inst->op[1] = cg_opd_reg(FAKE_REG_ARG0, 8);
				break;
			}
		}

		/* The last block returns one of the registers. */
		if (block_number + 1 == block_count) {
			first = data[fake_random_next(&state) % data_count];
			inst = cg_append(block, FAKE_OUT, 1, NULL);
			inst->op[0] = cg_opd_reg(first, 8);
			inst = cg_append(block, FAKE_MOV, 2, NULL);
			inst->op[0] = cg_opd_reg(FAKE_REG_ARG0, 8);
			inst->op[1] = cg_opd_reg(first, 8);
			cg_append(block, FAKE_RET, 0, NULL);
			continue;
		}

		/* A loop block counts its visit and jumps back while the count is below its limit. */
		is_loop = (counters[block_number] != CG_REG_NONE);
		if (is_loop) {
			counter = counters[block_number];
			step = cg_vreg_new(func, 0);
			limit = cg_vreg_new(func, 0);
			inst = cg_append(block, FAKE_LI, 2, NULL);
			inst->op[0] = cg_opd_reg(step, 8);
			inst->op[1] = cg_opd_imm(1, 8);
			inst = cg_append(block, FAKE_ADDT, 3, NULL);
			inst->op[0] = cg_opd_reg(counter, 8);
			inst->op[1] = cg_opd_reg(counter, 8);
			inst->op[2] = cg_opd_reg(step, 8);
			inst = cg_append(block, FAKE_LI, 2, NULL);
			inst->op[0] = cg_opd_reg(limit, 8);
			inst->op[1] = cg_opd_imm((int64_t)loop_limit[block_number], 8);
			inst = cg_append(block, FAKE_SUB, 3, NULL);
			inst->op[0] = cg_opd_reg(limit, 8);
			inst->op[1] = cg_opd_reg(limit, 8);
			inst->op[2] = cg_opd_reg(counter, 8);
			inst = cg_append(block, FAKE_JNZ, 2, NULL);
			inst->op[0] = cg_opd_reg(limit, 8);
			inst->op[1] = cg_opd_block(loop_header[block_number]);
			inst = cg_append(block, FAKE_BR, 1, NULL);
			inst->op[0] = cg_opd_block(block_number + 1);
			continue;
		}

		/* Another block ends in a jump to the next block, a two-way branch forward, or a conditional jump forward followed by a jump to the next block. */
		first = data[fake_random_next(&state) % data_count];
		target = block_number + 1 + (unsigned)(fake_random_next(&state) % (block_count - block_number - 1));
		kind = (unsigned)(fake_random_next(&state) % 3);
		if (kind == 0) {
			inst = cg_append(block, FAKE_BR, 1, NULL);
			inst->op[0] = cg_opd_block(block_number + 1);
		} else if (kind == 1) {
			inst = cg_append(block, FAKE_CBR, 3, NULL);
			inst->op[0] = cg_opd_reg(first, 8);
			inst->op[1] = cg_opd_block(target);
			inst->op[2] = cg_opd_block(block_number + 1);
		} else {
			inst = cg_append(block, FAKE_JNZ, 2, NULL);
			inst->op[0] = cg_opd_reg(first, 8);
			inst->op[1] = cg_opd_block(target);
			inst = cg_append(block, FAKE_BR, 1, NULL);
			inst->op[0] = cg_opd_block(block_number + 1);
		}
	}

	/* Releases the scratch tables. */
	free(data);
	free(counters);
	free(loop_header);
	free(loop_limit);
}

/* Lowers the IR subset the tests use into fake MIR. */
static int
fake_lower_function(
	struct cg_func *out,
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
{
	struct fake_lowering lowering;
	struct cg_block *block;
	struct cg_inst *inst;
	const struct ir_param *param;
	const struct ir_block *ir_block;
	uint32_t slot_number;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned param_number;
	const struct ir_slot *slot;

	/* Starts a lowering that keeps its tables outside the arena of the function. */
	memset(&lowering, 0, sizeof(lowering));
	lowering.out = out;
	lowering.module = module;
	lowering.func = func;
	lowering.diag = diag;
	lowering.regs = zc_xcalloc((size_t)func->vreg_count + 1, sizeof(cg_reg));
	lowering.slot_of = zc_xcalloc((size_t)func->vreg_count + 1, sizeof(uint32_t));

	/* The slots keep their numbers. */
	for (slot_number = 0;
	     slot_number < func->slots.count;
	     slot_number++) {
		slot = zc_vec_at(&func->slots, slot_number);
		cg_slot_new(out, slot->size, slot->align);
	}

	/* Makes a block for every IR block. */
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++)
		cg_block_new(out);

	/* The two argument registers hold the first two parameters. */
	block = cg_block_at(out, 0);
	for (param_number = 0;
	     param_number < func->params.count;
	     param_number++) {
		param = zc_vec_at(&func->params, param_number);
		if (param_number >= 2 || param->type == IR_BLK) {
			lowering_fail(&lowering, NULL, "the test machine takes at most two scalar parameters");
			break;
		}

		inst = cg_append(block, FAKE_MOV, 2, NULL);
		inst->op[0] = cg_opd_reg(lowering_reg(&lowering, param->vreg), 8);
		inst->op[1] = cg_opd_reg(param_number == 0 ? FAKE_REG_ARG0 : FAKE_REG_ARG1, 8);
	}

	/* Lowers the instructions of each block. */
	for (block_number = 0;
	     block_number < ir_block_count(func) && !lowering.failed;
	     block_number++) {
		ir_block = ir_block_at(func, block_number);
		block = cg_block_at(out, block_number);

		for (inst_number = 0;
		     inst_number < ir_inst_count(ir_block);
		     inst_number++)
			lower_instruction(&lowering, block, ir_inst_at(ir_block, inst_number));
	}

	/* Releases the tables. */
	free(lowering.regs);
	free(lowering.slot_of);

	/* Reports a function the test machine cannot take. */
	if (lowering.failed)
		return -1;

	/* Succeeded: the function is in machine form. */
	return 0;
}

/* Reports the uses, defs, ties and fixed registers of one fake instruction. */
static void
fake_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	/* Tells what each instruction does with its operands. */
	switch ((enum cg_fake_op)inst->opcode) {
	case FAKE_MOV:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		info->is_copy = 1;
		break;

	case FAKE_LI:
		info->flags[0] = CG_DEF;
		break;

	case FAKE_ADD:
	case FAKE_SUB:
	case FAKE_MUL:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		info->flags[2] = CG_USE;
		break;

	case FAKE_ADDT:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		info->flags[2] = CG_USE;
		info->tied[0] = 1;
		info->tied[1] = 0;
		break;

	case FAKE_LD:
	case FAKE_LEA:
		info->flags[0] = CG_DEF;
		break;

	case FAKE_ST:
		info->flags[1] = CG_USE;
		break;

	case FAKE_CALL:
		info->clobbers = fake_call_clobbers;
		info->implicit_uses = fake_call_uses;
		info->implicit_defs = fake_call_defs;
		info->is_call = 1;
		break;

	case FAKE_JNZ:
		info->flags[0] = CG_USE;
		info->is_terminator = 1;
		break;

	case FAKE_BR:
		info->is_terminator = 1;
		break;

	case FAKE_CBR:
		info->flags[0] = CG_USE;
		info->is_terminator = 1;
		break;

	case FAKE_RET:
		info->implicit_uses = fake_ret_uses;
		info->is_terminator = 1;
		break;

	case FAKE_OUT:
		info->flags[0] = CG_USE;
		break;
	}
}

/* Appends the blocks one fake terminator can reach. */
static void
fake_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	uint32_t *entry;

	/* A jump names the block after its register operand, a branch names two, a return none. */
	switch ((enum cg_fake_op)terminator->opcode) {
	case FAKE_JNZ:
		entry = zc_vec_push(succs);
		*entry = terminator->op[1].u.block;
		break;

	case FAKE_BR:
		entry = zc_vec_push(succs);
		*entry = terminator->op[0].u.block;
		break;

	case FAKE_CBR:
		entry = zc_vec_push(succs);
		*entry = terminator->op[1].u.block;
		entry = zc_vec_push(succs);
		*entry = terminator->op[2].u.block;
		break;

	default:
		break;
	}
}

/* Appends FAKE_LD or FAKE_ST of a spill slot. */
static void
fake_spill_code(
	struct cg_func *func,
	struct zc_vec *insts,
	cg_reg reg,
	unsigned reg_class,
	int32_t slot,
	int is_load)
{
	struct cg_inst *inst;

	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(reg_class);

	/* A load reads the slot into the register; a store writes the register to the slot. */
	inst = zc_vec_push(insts);
	if (is_load) {
		inst->opcode = FAKE_LD;
		inst->operand_count = 2;
		inst->op[0] = cg_opd_reg(reg, 8);
		inst->op[1] = cg_opd_slot((uint32_t)slot, 0, 8);
	} else {
		inst->opcode = FAKE_ST;
		inst->operand_count = 2;
		inst->op[0] = cg_opd_slot((uint32_t)slot, 0, 8);
		inst->op[1] = cg_opd_reg(reg, 8);
	}
}

/* Assigns slot offsets from register 7 and saves the callee-saved registers. */
static void
fake_finish_frame(
	struct cg_func *func)
{
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t saved_slots[9];
	cg_reg saved_regs[9];
	unsigned saved_count;
	unsigned saved_number;
	unsigned reg;
	unsigned max_align;
	uint32_t block_number;
	uint32_t inst_number;

	/* Gives each callee-saved register the allocation used a slot to be saved in. */
	saved_count = 0;
	for (reg = 1;
	     reg <= 8;
	     reg++) {
		if ((func->used_callee_saved & ((uint64_t)1 << reg)) == 0)
			continue;

		saved_regs[saved_count] = reg;
		saved_slots[saved_count] = cg_slot_new(func, 8, 8);
		saved_count++;
	}

	/* The prologue saves them at the top of the entry block. */
	block = cg_block_at(func, 0);
	for (saved_number = 0;
	     saved_number < saved_count;
	     saved_number++) {
		inst = cg_insert(block, saved_number, FAKE_ST, 2, NULL);
		inst->op[0] = cg_opd_slot(saved_slots[saved_number], 0, 8);
		inst->op[1] = cg_opd_reg(saved_regs[saved_number], 8);
	}

	/* The epilogue restores them in front of every return. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			if (cg_inst_at(block, inst_number)->opcode != FAKE_RET)
				continue;

			for (saved_number = 0;
			     saved_number < saved_count;
			     saved_number++) {
				inst = cg_insert(block, inst_number, FAKE_LD, 2, NULL);
				inst->op[0] = cg_opd_reg(saved_regs[saved_number], 8);
				inst->op[1] = cg_opd_slot(saved_slots[saved_number], 0, 8);
				inst_number++;
			}
		}
	}

	/* Lays the slots out from the frame register and rewrites the slot operands. */
	func->frame_size = cg_frame_assign(func, 0, &max_align);
	cg_frame_resolve_slots(func, FAKE_REG_FRAME, 0);
}

/* Writes fake instructions in the machine's own syntax. */
static void
fake_emit_body(
	const struct cg_func *func,
	const struct ir_module *module,
	struct zc_buf *out)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t func_symbol;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;
	const char *mnemonic;

	/* The labels are numbered by the function's symbol. */
	func_symbol = ir_symbol_find(module, func->name);
	if (func_symbol == IR_NONE)
		zc_internal_error(__FILE__, __LINE__, "function without a symbol");

	/* Writes each block: its label, then its instructions. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		cg_emit_block_label(module, func_symbol, block_number, out);
		zc_buf_puts(out, ":\n");

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);

			switch ((enum cg_fake_op)inst->opcode) {
			case FAKE_MOV:
				mnemonic = "mov";
				break;
			case FAKE_LI:
				mnemonic = "li";
				break;
			case FAKE_ADD:
				mnemonic = "add";
				break;
			case FAKE_SUB:
				mnemonic = "sub";
				break;
			case FAKE_MUL:
				mnemonic = "mul";
				break;
			case FAKE_ADDT:
				mnemonic = "addt";
				break;
			case FAKE_LD:
				mnemonic = "ld";
				break;
			case FAKE_ST:
				mnemonic = "st";
				break;
			case FAKE_LEA:
				mnemonic = "lea";
				break;
			case FAKE_CALL:
				mnemonic = "call";
				break;
			case FAKE_JNZ:
				mnemonic = "jnz";
				break;
			case FAKE_BR:
				mnemonic = "br";
				break;
			case FAKE_CBR:
				mnemonic = "cbr";
				break;
			case FAKE_RET:
				mnemonic = "ret";
				break;
			case FAKE_OUT:
				mnemonic = "out";
				break;
			default:
				zc_internal_error(__FILE__, __LINE__, "unknown instruction of the test machine");
				mnemonic = "";
				break;
			}

			zc_buf_printf(out, "\tfake.%s", mnemonic);
			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				if (position == 0)
					zc_buf_putc(out, ' ');
				else
					zc_buf_puts(out, ", ");

				emit_operand(&inst->op[position], module, func_symbol, out);
			}

			zc_buf_putc(out, '\n');
		}
	}
}

/*
 * Returns r1 to r8, or v<number> for a virtual register.
 *
 * The name of a virtual register is built in one of a few buffers that are
 * used in turn, so several names can be in use at once; a name stays valid
 * for the next three calls.
 */
static const char *
fake_register_name(
	cg_reg reg,
	unsigned size)
{
	static char names[4][16];
	static unsigned next_name;
	static const char *const physical[] = { "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8" };
	char digits[12];
	char *name;
	unsigned digit_count;
	unsigned number;
	unsigned index;

	ZC_UNUSED_PARAMETER(size);

	/* A physical register has a fixed name. */
	if (reg >= 1 && reg <= 8)
		return physical[reg];

	/* Anything else but a virtual register has no name. */
	if (reg < CG_VREG_BASE)
		return "r?";

	/* Writes v and the number of the virtual register in the next buffer. */
	name = names[next_name];
	next_name = (next_name + 1) % 4;
	number = reg - CG_VREG_BASE;
	digit_count = 0;
	do {
		digits[digit_count] = (char)('0' + number % 10);
		digit_count++;
		number /= 10;
	} while (number > 0 && digit_count < sizeof(digits));

	name[0] = 'v';
	for (index = 0;
	     index < digit_count;
	     index++)
		name[1 + index] = digits[digit_count - 1 - index];

	name[1 + digit_count] = '\0';

	/* Succeeded: the name. */
	return name;
}

/* Returns the next value of a xorshift generator: the same seed gives the same values on every host. */
static uint64_t
fake_random_next(
	uint64_t *state)
{
	uint64_t value;

	/* Mixes the state with shifts and exclusive ors. */
	value = *state;
	value ^= value << 13;
	value ^= value >> 7;
	value ^= value << 17;
	*state = value;

	/* Succeeded: the new state is the value. */
	return value;
}

/* Returns the machine register made for an IR register, making it on first use. */
static cg_reg
lowering_reg(
	struct fake_lowering *lowering,
	ir_vreg vreg)
{
	/* An IR register is numbered from 1 up to the function's count. */
	if (vreg == 0 || vreg > lowering->func->vreg_count)
		zc_internal_error(__FILE__, __LINE__, "IR register out of range");

	/* Makes the machine register the first time the IR register is named. */
	if (lowering->regs[vreg] == CG_REG_NONE)
		lowering->regs[vreg] = cg_vreg_new(lowering->out, 0);

	/* Succeeded: the machine register. */
	return lowering->regs[vreg];
}

/* Returns a machine register that holds an operand: its register, or a new one set to the constant. */
static cg_reg
lowering_operand(
	struct fake_lowering *lowering,
	struct cg_block *block,
	const struct ir_operand *operand)
{
	struct cg_inst *inst;
	cg_reg reg;

	/* A register operand is the register itself, unless it is an address of a slot, which is no value in the test machine. */
	if (operand->kind == IR_OPD_VREG) {
		if (lowering->slot_of[operand->u.vreg] != 0) {
			lowering_fail(lowering, NULL, "the test machine does not take the address of a slot as a value");
			return lowering_reg(lowering, operand->u.vreg);
		}

		return lowering_reg(lowering, operand->u.vreg);
	}

	/* A constant is put in a new register. */
	if (operand->kind == IR_OPD_IMM) {
		reg = cg_vreg_new(lowering->out, 0);
		inst = cg_append(block, FAKE_LI, 2, NULL);
		inst->op[0] = cg_opd_reg(reg, 8);
		inst->op[1] = cg_opd_imm((int64_t)operand->u.imm, 8);
		return reg;
	}

	/* Nothing else is a value of the test machine. */
	lowering_fail(lowering, NULL, "the test machine takes registers and constants only");
	return cg_vreg_new(lowering->out, 0);
}

/* Reports an instruction the test machine does not take. */
static void
lowering_fail(
	struct fake_lowering *lowering,
	const struct ir_inst *inst,
	const char *text)
{
	const struct zc_loc *loc;

	/* Names the instruction's position when there is one. */
	loc = NULL;
	if (inst != NULL)
		loc = &inst->loc;

	zc_error(lowering->diag, loc, "%s", text);
	lowering->failed = 1;
}

/* Lowers one IR instruction into the block. */
static void
lower_instruction(
	struct fake_lowering *lowering,
	struct cg_block *block,
	const struct ir_inst *inst)
{
	struct cg_inst *machine;
	cg_reg destination;
	cg_reg left;
	cg_reg right;
	uint32_t address_slot;

	/* Each IR operation has its own lowering. */
	switch (inst->op) {
	case IR_CONST:
		/* An integer constant. */
		destination = lowering_reg(lowering, inst->result);
		machine = cg_append(block, FAKE_LI, 2, &inst->loc);
		machine->op[0] = cg_opd_reg(destination, 8);
		machine->op[1] = cg_opd_imm((int64_t)inst->imm_low, 8);
		break;

	case IR_COPY:
		/* A copy of a register or a constant. */
		destination = lowering_reg(lowering, inst->result);
		if (inst->a[0].kind == IR_OPD_IMM) {
			machine = cg_append(block, FAKE_LI, 2, &inst->loc);
			machine->op[0] = cg_opd_reg(destination, 8);
			machine->op[1] = cg_opd_imm((int64_t)inst->a[0].u.imm, 8);
		} else {
			left = lowering_operand(lowering, block, &inst->a[0]);
			machine = cg_append(block, FAKE_MOV, 2, &inst->loc);
			machine->op[0] = cg_opd_reg(destination, 8);
			machine->op[1] = cg_opd_reg(left, 8);
		}
		break;

	case IR_TRUNC:
		/* The test machine has one width, so narrowing is a copy. */
		destination = lowering_reg(lowering, inst->result);
		left = lowering_operand(lowering, block, &inst->a[0]);
		machine = cg_append(block, FAKE_MOV, 2, &inst->loc);
		machine->op[0] = cg_opd_reg(destination, 8);
		machine->op[1] = cg_opd_reg(left, 8);
		break;

	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
		/* Three-address arithmetic. */
		left = lowering_operand(lowering, block, &inst->a[0]);
		right = lowering_operand(lowering, block, &inst->a[1]);
		destination = lowering_reg(lowering, inst->result);
		if (inst->op == IR_ADD)
			machine = cg_append(block, FAKE_ADD, 3, &inst->loc);
		else if (inst->op == IR_SUB)
			machine = cg_append(block, FAKE_SUB, 3, &inst->loc);
		else
			machine = cg_append(block, FAKE_MUL, 3, &inst->loc);

		machine->op[0] = cg_opd_reg(destination, 8);
		machine->op[1] = cg_opd_reg(left, 8);
		machine->op[2] = cg_opd_reg(right, 8);
		break;

	case IR_SLOTADDR:
		/* The address of a slot is not a value; loads and stores through it name the slot. */
		lowering->slot_of[inst->result] = inst->slot + 1;
		break;

	case IR_LOAD:
		/* A load through the address of a slot. */
		if (inst->a[0].kind != IR_OPD_VREG || lowering->slot_of[inst->a[0].u.vreg] == 0) {
			lowering_fail(lowering, inst, "the test machine loads through the address of a slot only");
			break;
		}

		address_slot = lowering->slot_of[inst->a[0].u.vreg] - 1;
		destination = lowering_reg(lowering, inst->result);
		machine = cg_append(block, FAKE_LD, 2, &inst->loc);
		machine->op[0] = cg_opd_reg(destination, 8);
		machine->op[1] = cg_opd_slot(address_slot, inst->offset, 8);
		break;

	case IR_STORE:
		/* A store through the address of a slot. */
		if (inst->a[0].kind != IR_OPD_VREG || lowering->slot_of[inst->a[0].u.vreg] == 0) {
			lowering_fail(lowering, inst, "the test machine stores through the address of a slot only");
			break;
		}

		address_slot = lowering->slot_of[inst->a[0].u.vreg] - 1;
		left = lowering_operand(lowering, block, &inst->a[1]);
		machine = cg_append(block, FAKE_ST, 2, &inst->loc);
		machine->op[0] = cg_opd_slot(address_slot, inst->offset, 8);
		machine->op[1] = cg_opd_reg(left, 8);
		break;

	case IR_CALL:
		lower_call(lowering, block, inst);
		break;

	case IR_BR:
		machine = cg_append(block, FAKE_BR, 1, &inst->loc);
		machine->op[0] = cg_opd_block(inst->a[0].u.block);
		break;

	case IR_CBR:
		left = lowering_operand(lowering, block, &inst->a[0]);
		machine = cg_append(block, FAKE_CBR, 3, &inst->loc);
		machine->op[0] = cg_opd_reg(left, 8);
		machine->op[1] = cg_opd_block(inst->a[1].u.block);
		machine->op[2] = cg_opd_block(inst->a[2].u.block);
		break;

	case IR_RET:
		/* A returned value goes to register 1. */
		if (inst->a[0].kind != IR_OPD_NONE) {
			left = lowering_operand(lowering, block, &inst->a[0]);
			machine = cg_append(block, FAKE_MOV, 2, &inst->loc);
			machine->op[0] = cg_opd_reg(FAKE_REG_ARG0, 8);
			machine->op[1] = cg_opd_reg(left, 8);
		}

		cg_append(block, FAKE_RET, 0, &inst->loc);
		break;

	default:
		lowering_fail(lowering, inst, "the test machine does not take this IR operation");
		break;
	}
}

/* Lowers a call: a call to out is the output instruction, any other direct call passes two arguments in registers 1 and 2 and returns in register 1. */
static void
lower_call(
	struct fake_lowering *lowering,
	struct cg_block *block,
	const struct ir_inst *inst)
{
	const struct ir_call *call;
	const struct ir_symbol *callee;
	struct cg_inst *machine;
	cg_reg value;
	cg_reg destination;
	unsigned argument_number;
	int is_output;

	/* Only a direct call to a symbol is taken, with at most two scalar arguments. */
	call = inst->call;
	if (call->callee.kind != IR_OPD_GLOBAL || call->arg_count > 2) {
		lowering_fail(lowering, inst, "the test machine takes direct calls with at most two arguments");
		return;
	}

	/* A call to the symbol named out puts its argument in the run's output. */
	callee = ir_symbol_at(lowering->module, call->callee.u.global.symbol);
	is_output = (strcmp(callee->name, "out") == 0);
	if (is_output) {
		if (call->arg_count != 1) {
			lowering_fail(lowering, inst, "out takes one argument");
			return;
		}

		value = lowering_operand(lowering, block, &call->args[0].value);
		machine = cg_append(block, FAKE_OUT, 1, &inst->loc);
		machine->op[0] = cg_opd_reg(value, 8);
		return;
	}

	/* Puts the arguments in the argument registers. */
	for (argument_number = 0;
	     argument_number < call->arg_count;
	     argument_number++) {
		value = lowering_operand(lowering, block, &call->args[argument_number].value);
		machine = cg_append(block, FAKE_MOV, 2, &inst->loc);
		machine->op[0] = cg_opd_reg(argument_number == 0 ? FAKE_REG_ARG0 : FAKE_REG_ARG1, 8);
		machine->op[1] = cg_opd_reg(value, 8);
	}

	/* The call itself; the symbol operand is the symbol's number plus one. */
	machine = cg_append(block, FAKE_CALL, 1, &inst->loc);
	machine->op[0] = cg_opd_sym(call->callee.u.global.symbol + 1, 0, CG_REF_CALL);

	/* The result comes back in register 1. */
	if (call->ret_type != IR_VOID) {
		destination = lowering_reg(lowering, inst->result);
		machine = cg_append(block, FAKE_MOV, 2, &inst->loc);
		machine->op[0] = cg_opd_reg(destination, 8);
		machine->op[1] = cg_opd_reg(FAKE_REG_ARG0, 8);
	}
}

/* Writes one operand in the test machine's syntax. */
static void
emit_operand(
	const struct cg_operand *operand,
	const struct ir_module *module,
	uint32_t func_symbol,
	struct zc_buf *out)
{
	int64_t displacement;
	uint64_t magnitude;

	/* Each kind of operand has its own spelling. */
	switch (operand->kind) {
	case CG_OPD_REG:
		zc_buf_puts(out, fake_register_name(operand->u.reg, operand->size));
		break;

	case CG_OPD_IMM:
		/* The sign and the magnitude are written apart so that the smallest value is not negated. */
		if (operand->u.imm < 0) {
			magnitude = (uint64_t)0 - (uint64_t)operand->u.imm;
			zc_buf_printf(out, "-%lu", (unsigned long)magnitude);
		} else {
			zc_buf_printf(out, "%lu", (unsigned long)operand->u.imm);
		}
		break;

	case CG_OPD_MEM:
		/* A memory operand is the base register, an optional index with its scale, and the displacement. */
		if (operand->u.mem.slot >= 0)
			zc_internal_error(__FILE__, __LINE__, "slot operand left in a laid out function");

		zc_buf_putc(out, '[');
		if (operand->u.mem.base != CG_REG_NONE)
			zc_buf_puts(out, fake_register_name(operand->u.mem.base, 8));

		if (operand->u.mem.index != CG_REG_NONE) {
			zc_buf_putc(out, '+');
			zc_buf_puts(out, fake_register_name(operand->u.mem.index, 8));
			zc_buf_printf(out, "*%u", operand->u.mem.scale);
		}

		displacement = operand->u.mem.disp;
		if (displacement < 0) {
			magnitude = (uint64_t)0 - (uint64_t)displacement;
			zc_buf_printf(out, "-%lu", (unsigned long)magnitude);
		} else {
			zc_buf_printf(out, "+%lu", (unsigned long)displacement);
		}

		zc_buf_putc(out, ']');
		break;

	case CG_OPD_SYM:
		cg_emit_symbol_name(module, operand->u.sym.symbol, out);
		break;

	case CG_OPD_BLOCK:
		cg_emit_block_label(module, func_symbol, operand->u.block, out);
		break;

	case CG_OPD_NONE:
		break;
	}
}

/* Computes the address of a memory operand: a slot that is not laid out yet is at its own place, anything else is base + index * scale + displacement. */
static int
run_address(
	const struct fake_run *run,
	const struct cg_operand *operand,
	uint64_t *address)
{
	uint64_t sum;

	/* Only a memory operand has an address. */
	if (operand->kind != CG_OPD_MEM)
		return -1;

	/* Adds the parts of the address with wrapping arithmetic. */
	sum = (uint64_t)operand->u.mem.disp;
	if (operand->u.mem.slot >= 0)
		sum += run->slot_address[operand->u.mem.slot];

	if (operand->u.mem.base != CG_REG_NONE) {
		if (operand->u.mem.base >= run->reg_count)
			return -1;

		sum += (uint64_t)run->regs[operand->u.mem.base];
	}

	if (operand->u.mem.index != CG_REG_NONE) {
		if (operand->u.mem.index >= run->reg_count)
			return -1;

		sum += (uint64_t)run->regs[operand->u.mem.index] * operand->u.mem.scale;
	}

	/* The whole eight bytes must be inside the memory. */
	if (sum > FAKE_MEMORY_SIZE - 8)
		return -1;

	/* Succeeded: the address. */
	*address = sum;
	return 0;
}

/* Reads the value of a register operand. */
static int
run_value(
	const struct fake_run *run,
	const struct cg_operand *operand,
	int64_t *value)
{
	/* Only a register operand holds a value. */
	if (operand->kind != CG_OPD_REG)
		return -1;

	if (operand->u.reg == CG_REG_NONE || operand->u.reg >= run->reg_count)
		return -1;

	/* Succeeded: the register's value. */
	*value = run->regs[operand->u.reg];
	return 0;
}
