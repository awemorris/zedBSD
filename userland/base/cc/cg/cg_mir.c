/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The machine representation: functions, blocks, virtual registers, slots,
 * instructions and operands, the control-flow graph from the targets'
 * terminators, and the MIR checks (rules M1 to M9) run before and after
 * allocation.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

static struct cg_block *block_alloc(struct cg_func *func);
static int verify_operand(const struct cg_func *func, const struct cg_target_ops *ops, const struct cg_inst *inst, unsigned position, int allocated, struct zc_diag *diag);
static int verify_class_limit(const struct cg_func *func, const struct cg_target_ops *ops, const struct cg_inst *inst, const struct cg_operand_info *info, struct zc_diag *diag);
static void inst_info(const struct cg_target_ops *ops, const struct cg_inst *inst, struct cg_operand_info *info);
static int register_is_valid(const struct cg_func *func, cg_reg reg);
static int verify_register(const struct cg_func *func, const struct cg_target_ops *ops, const struct cg_inst *inst, unsigned position, cg_reg reg, int allocated, struct zc_diag *diag);
static int verify_terminator(const struct cg_func *func, const struct cg_inst *inst, const struct cg_operand_info *info, int is_first, struct zc_diag *diag);
static int verify_block(const struct cg_func *func, const struct cg_target_ops *ops, const struct cg_block *block, int allocated, struct zc_diag *diag);

/*
 * Initializes an empty machine function named name whose small data goes into arena.
 */
void
cg_func_init(
	struct cg_func *func,
	struct zc_arena *arena,
	const char *name)
{
	/* Starts from an empty function that borrows the arena and the name. */
	memset(func, 0, sizeof(*func));
	func->name = name;
	func->arena = arena;

	/* Prepares the lists of blocks, register classes and slots. */
	zc_vec_init(&func->blocks, sizeof(struct cg_block *));
	zc_vec_init(&func->vreg_class, sizeof(unsigned char));
	zc_vec_init(&func->slots, sizeof(struct cg_slot));
}

/*
 * Frees a machine function's blocks, instructions and tables.
 */
void
cg_func_free(
	struct cg_func *func)
{
	size_t block_number;
	struct cg_block *block;

	/* Releases the instruction and successor lists of every block; the blocks themselves live in the arena. */
	for (block_number = 0;
	     block_number < func->blocks.count;
	     block_number++) {
		block = cg_block_at(func, (uint32_t)block_number);
		zc_vec_free(&block->insts);
		zc_vec_free(&block->succs);
	}

	/* Releases the function's own tables. */
	zc_vec_free(&func->blocks);
	zc_vec_free(&func->vreg_class);
	zc_vec_free(&func->slots);
	func->vreg_count = 0;
}

/*
 * Appends a new empty block and returns it.
 */
struct cg_block *
cg_block_new(
	struct cg_func *func)
{
	struct cg_block *block;
	struct cg_block **entry;

	/* Creates the block with its empty lists. */
	block = block_alloc(func);

	/* Appends the block to the function; its position is its number. */
	entry = zc_vec_push(&func->blocks);
	*entry = block;
	block->index = (uint32_t)(func->blocks.count - 1);

	/* Succeeded: the new block. */
	return block;
}

/*
 * Returns the block numbered index.
 */
struct cg_block *
cg_block_at(
	const struct cg_func *func,
	uint32_t index)
{
	struct cg_block **entry;

	/* Looks the block up in the list of blocks. */
	entry = zc_vec_at(&func->blocks, index);

	/* Succeeded: the block of that number. */
	return *entry;
}

/*
 * Returns the number of blocks.
 */
uint32_t
cg_block_count(
	const struct cg_func *func)
{
	/* Succeeded: the length of the block list. */
	return (uint32_t)func->blocks.count;
}

/*
 * Returns a new virtual register of reg_class (numbered from CG_VREG_BASE).
 */
cg_reg
cg_vreg_new(
	struct cg_func *func,
	unsigned reg_class)
{
	unsigned char *entry;
	cg_reg reg;

	/* A class number must fit the byte the table keeps. */
	if (reg_class > 255)
		zc_internal_error(__FILE__, __LINE__, "register class does not fit a byte");

	/* Records the class of the new register; its position in the table is its number. */
	entry = zc_vec_push(&func->vreg_class);
	*entry = (unsigned char)reg_class;
	reg = CG_VREG_BASE + func->vreg_count;
	func->vreg_count++;

	/* Succeeded: the new virtual register. */
	return reg;
}

/*
 * Returns the class of a virtual register.
 */
unsigned
cg_vreg_class(
	const struct cg_func *func,
	cg_reg reg)
{
	unsigned char *entry;

	/* Only a virtual register of this function has a class. */
	if (reg < CG_VREG_BASE || reg - CG_VREG_BASE >= func->vreg_count)
		zc_internal_error(__FILE__, __LINE__, "class of a register that is not a virtual register");

	/* Succeeded: the class recorded when the register was made. */
	entry = zc_vec_at(&func->vreg_class, reg - CG_VREG_BASE);
	return *entry;
}

/*
 * Tells whether reg is a virtual register: 1 or 0.
 */
int
cg_reg_is_virtual(
	cg_reg reg)
{
	/* A register from the base on is virtual. */
	if (reg >= CG_VREG_BASE)
		return 1;

	/* Succeeded: a physical register or none. */
	return 0;
}

/*
 * Returns a new frame slot of size and align.
 */
uint32_t
cg_slot_new(
	struct cg_func *func,
	uint64_t size,
	unsigned align)
{
	struct cg_slot *slot;

	/* Creates the slot: unplaced and not a spill slot until the frame layout and the allocator say so. */
	slot = zc_vec_push(&func->slots);
	slot->size = size;
	slot->align = align;
	slot->offset = 0;
	slot->is_spill = 0;
	slot->scope = 0;

	/* Succeeded: the number of the new slot. */
	return (uint32_t)(func->slots.count - 1);
}

/*
 * Returns the slot numbered index.
 */
struct cg_slot *
cg_slot_at(
	const struct cg_func *func,
	uint32_t index)
{
	struct cg_slot *slot;

	/* Looks the slot up in the slot list. */
	slot = zc_vec_at(&func->slots, index);

	/* Succeeded: the slot of that number. */
	return slot;
}

/*
 * Returns the number of slots.
 */
uint32_t
cg_slot_count(
	const struct cg_func *func)
{
	/* Succeeded: the length of the slot list. */
	return (uint32_t)func->slots.count;
}

/*
 * Appends an instruction with operand_count empty operands; the pointer is invalidated by the next change to the block.
 */
struct cg_inst *
cg_append(
	struct cg_block *block,
	uint32_t opcode,
	unsigned operand_count,
	const struct zc_loc *loc)
{
	struct cg_inst *inst;

	/* An instruction holds a fixed number of operands at most. */
	if (operand_count > CG_MAX_OPERANDS)
		zc_internal_error(__FILE__, __LINE__, "machine instruction with too many operands");

	/* Adds the instruction; its operands start empty because the new item is zero-filled. */
	inst = zc_vec_push(&block->insts);
	inst->opcode = opcode;
	inst->operand_count = operand_count;

	/* Copies the source position when the caller has one. */
	if (loc != NULL)
		inst->loc = *loc;

	/* Succeeded: the new last instruction. */
	return inst;
}

/*
 * Inserts an instruction before position; the pointer is invalidated by the next change to the block.
 */
struct cg_inst *
cg_insert(
	struct cg_block *block,
	uint32_t position,
	uint32_t opcode,
	unsigned operand_count,
	const struct zc_loc *loc)
{
	struct cg_inst *inst;
	struct cg_inst added;
	unsigned char *items;
	size_t item_size;
	size_t moved_count;

	/* A position past the end is a bug of the caller. */
	if (position > block->insts.count)
		zc_internal_error(__FILE__, __LINE__, "machine instruction inserted past the end of its block");

	/* Appends the instruction first and keeps a copy of it, because moving the others overwrites its place at the end. */
	inst = cg_append(block, opcode, operand_count, loc);
	added = *inst;

	/* Shifts the instructions from the position on up by one and puts the new one in the gap. */
	items = block->insts.items;
	item_size = block->insts.item_size;
	moved_count = block->insts.count - 1 - position;
	memmove(items + (position + 1) * item_size, items + position * item_size, moved_count * item_size);
	memcpy(items + position * item_size, &added, item_size);

	/* Succeeded: the instruction at its new place. */
	return (struct cg_inst *)(items + position * item_size);
}

/*
 * Returns the instruction numbered index of a block.
 */
struct cg_inst *
cg_inst_at(
	const struct cg_block *block,
	uint32_t index)
{
	struct cg_inst *inst;

	/* Looks the instruction up in the block's list. */
	inst = zc_vec_at(&block->insts, index);

	/* Succeeded: the instruction of that number. */
	return inst;
}

/*
 * Returns the number of instructions of a block.
 */
uint32_t
cg_inst_count(
	const struct cg_block *block)
{
	/* Succeeded: the length of the instruction list. */
	return (uint32_t)block->insts.count;
}

/*
 * Returns an empty operand.
 */
struct cg_operand
cg_opd_none(void)
{
	struct cg_operand operand;

	/* An operand of no kind is all zero. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = CG_OPD_NONE;

	/* Succeeded: the empty operand. */
	return operand;
}

/*
 * Returns a register operand accessed with size bytes.
 */
struct cg_operand
cg_opd_reg(
	cg_reg reg,
	unsigned size)
{
	struct cg_operand operand;

	/* Builds a register operand. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = CG_OPD_REG;
	operand.size = size;
	operand.u.reg = reg;

	/* Succeeded: the register operand. */
	return operand;
}

/*
 * Returns an immediate operand.
 */
struct cg_operand
cg_opd_imm(
	int64_t value,
	unsigned size)
{
	struct cg_operand operand;

	/* Builds an immediate operand. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = CG_OPD_IMM;
	operand.size = size;
	operand.u.imm = value;

	/* Succeeded: the immediate operand. */
	return operand;
}

/*
 * Returns a memory operand base + index * scale + disp.
 */
struct cg_operand
cg_opd_mem(
	cg_reg base,
	cg_reg index,
	unsigned scale,
	int64_t disp,
	unsigned size)
{
	struct cg_operand operand;

	/* Builds a memory operand that names registers only: no frame slot and no symbol. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = CG_OPD_MEM;
	operand.size = size;
	operand.u.mem.base = base;
	operand.u.mem.index = index;
	operand.u.mem.scale = scale;
	operand.u.mem.extend = CG_MEM_EXT_NONE;
	operand.u.mem.disp = disp;
	operand.u.mem.slot = -1;
	operand.u.mem.symbol = 0;
	operand.u.mem.ref = CG_REF_PCREL;

	/* Succeeded: the memory operand. */
	return operand;
}

/*
 * Returns a memory operand on a frame slot, resolved after frame layout.
 */
struct cg_operand
cg_opd_slot(
	uint32_t slot,
	int64_t disp,
	unsigned size)
{
	struct cg_operand operand;

	/* Builds a memory operand with no register: the frame layout adds the base register and the slot's offset. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = CG_OPD_MEM;
	operand.size = size;
	operand.u.mem.base = CG_REG_NONE;
	operand.u.mem.index = CG_REG_NONE;
	operand.u.mem.scale = 1;
	operand.u.mem.disp = disp;
	operand.u.mem.slot = (int32_t)slot;
	operand.u.mem.symbol = 0;
	operand.u.mem.ref = CG_REF_PCREL;

	/* Succeeded: the slot memory operand. */
	return operand;
}

/*
 * Symbol = index + 1.
 */
struct cg_operand
cg_opd_symmem(
	uint32_t symbol,
	int64_t disp,
	enum cg_sym_ref ref,
	unsigned size)
{
	struct cg_operand operand;

	/* Builds a memory operand that names a symbol and no register. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = CG_OPD_MEM;
	operand.size = size;
	operand.u.mem.base = CG_REG_NONE;
	operand.u.mem.index = CG_REG_NONE;
	operand.u.mem.scale = 1;
	operand.u.mem.disp = disp;
	operand.u.mem.slot = -1;
	operand.u.mem.symbol = symbol;
	operand.u.mem.ref = ref;

	/* Succeeded: the symbol memory operand. */
	return operand;
}

/*
 * Symbol = index + 1.
 */
struct cg_operand
cg_opd_sym(
	uint32_t symbol,
	int64_t addend,
	enum cg_sym_ref ref)
{
	struct cg_operand operand;

	/* Builds a symbol operand. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = CG_OPD_SYM;
	operand.u.sym.symbol = symbol;
	operand.u.sym.addend = addend;
	operand.u.sym.ref = ref;

	/* Succeeded: the symbol operand. */
	return operand;
}

/*
 * Returns a block operand.
 */
struct cg_operand
cg_opd_block(
	uint32_t block)
{
	struct cg_operand operand;

	/* Builds a block operand. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = CG_OPD_BLOCK;
	operand.u.block = block;

	/* Succeeded: the block operand. */
	return operand;
}

/*
 * Fills every block's successors from the successors of all its terminators.
 */
void
cg_func_compute_cfg(
	struct cg_func *func,
	const struct cg_target_ops *ops)
{
	struct cg_block *block;
	struct cg_inst *inst;
	struct cg_operand_info info;
	struct zc_vec targets;
	uint32_t block_number;
	uint32_t inst_number;
	size_t target_number;
	size_t known_number;
	uint32_t target;
	uint32_t *known;
	uint32_t *added;
	int found_terminator;
	int duplicate;

	/* Collects what one terminator reaches in a scratch list before it is merged into the block's list. */
	zc_vec_init(&targets, sizeof(uint32_t));

	/* Computes the successors of every block. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		zc_vec_truncate(&block->succs, 0);
		found_terminator = 0;

		/* Asks the target for the successors of every terminator, in order. */
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			inst_info(ops, inst, &info);
			if (!info.is_terminator)
				continue;

			found_terminator = 1;
			zc_vec_truncate(&targets, 0);
			ops->successors(inst, &targets);

			/* Adds each block the terminator reaches unless the block already has it. */
			for (target_number = 0;
			     target_number < targets.count;
			     target_number++) {
				target = *(uint32_t *)zc_vec_at(&targets, target_number);

				/* A target block must exist. */
				if (target >= cg_block_count(func))
					zc_internal_error(__FILE__, __LINE__, "terminator reaches a block that does not exist");

				duplicate = 0;
				for (known_number = 0;
				     known_number < block->succs.count;
				     known_number++) {
					known = zc_vec_at(&block->succs, known_number);
					if (*known == target)
						duplicate = 1;
				}

				/* The first occurrence of a block keeps its place. */
				if (duplicate)
					continue;

				added = zc_vec_push(&block->succs);
				*added = target;
			}
		}

		/* A block without a terminator has no end. */
		if (!found_terminator)
			zc_internal_error(__FILE__, __LINE__, "block without a terminator");
	}

	/* Releases the scratch list. */
	zc_vec_free(&targets);
}

/*
 * 0, or -1.
 */
int
cg_verify(
	const struct cg_func *func,
	const struct cg_target_ops *ops,
	int allocated,
	struct zc_diag *diag)
{
	uint32_t block_number;
	int status;
	int block_status;

	/* Checks every block and goes on after a failure so that one run reports every fault. */
	status = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block_status = verify_block(func, ops, cg_block_at(func, block_number), allocated, diag);
		if (block_status != 0)
			status = -1;
	}

	/* Reports whether any block was faulty. */
	if (status != 0)
		return -1;

	/* Succeeded: the machine function is well formed. */
	return 0;
}

/* Allocates a block in the function's arena with its instruction and successor lists. */
static struct cg_block *
block_alloc(
	struct cg_func *func)
{
	struct cg_block *block;

	/* Takes the block from the arena, which is zero-filled. */
	block = zc_arena_alloc(func->arena, sizeof(*block), 8);

	/* Prepares the lists of the block. */
	zc_vec_init(&block->insts, sizeof(struct cg_inst));
	zc_vec_init(&block->succs, sizeof(uint32_t));

	/* Succeeded: the new block. */
	return block;
}

/* Asks the target about one instruction and starts from a neutral answer, so a target that leaves a field alone says nothing about it. */
static void
inst_info(
	const struct cg_target_ops *ops,
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	unsigned position;

	/* Starts from an answer of no flags, no ties, no fixed registers and no implicit registers. */
	memset(info, 0, sizeof(*info));
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++)
		info->tied[position] = -1;

	/* Lets the target fill in what it knows about this instruction. */
	ops->operand_info(inst, info);
}

/* Tells whether reg is a physical register of the target numbering or a virtual register of this function. */
static int
register_is_valid(
	const struct cg_func *func,
	cg_reg reg)
{
	/* Physical registers are 1 to 254. */
	if (reg >= 1 && reg <= 254)
		return 1;

	/* Virtual registers are the ones the function made. */
	if (reg >= CG_VREG_BASE && reg - CG_VREG_BASE < func->vreg_count)
		return 1;

	/* Succeeded: nothing else is a register. */
	return 0;
}

/* Checks one register of an operand: it exists, has a known class and is physical once allocation is done. */
static int
verify_register(
	const struct cg_func *func,
	const struct cg_target_ops *ops,
	const struct cg_inst *inst,
	unsigned position,
	cg_reg reg,
	int allocated,
	struct zc_diag *diag)
{
	unsigned reg_class;
	int valid;

	/* A register must be one the function or the target knows. */
	valid = register_is_valid(func, reg);
	if (!valid) {
		zc_error(diag, &inst->loc, "%s: operand %u names the register %lu that does not exist", func->name, position, (unsigned long)reg);
		return -1;
	}

	/* A physical register needs no further check. */
	if (reg < CG_VREG_BASE)
		return 0;

	/* After allocation no virtual register may remain. */
	if (allocated) {
		zc_error(diag, &inst->loc, "%s: operand %u still names a virtual register after allocation", func->name, position);
		return -1;
	}

	/* The class of a virtual register must be one of the target's classes. */
	reg_class = cg_vreg_class(func, reg);
	if (reg_class >= ops->class_count) {
		zc_error(diag, &inst->loc, "%s: operand %u names a virtual register of the class %u that the target does not have", func->name, position, reg_class);
		return -1;
	}

	/* Succeeded: the register is usable. */
	return 0;
}

/* Checks one operand's kind, register class and allocation state. */
static int
verify_operand(
	const struct cg_func *func,
	const struct cg_target_ops *ops,
	const struct cg_inst *inst,
	unsigned position,
	int allocated,
	struct zc_diag *diag)
{
	const struct cg_operand *operand;
	struct cg_operand_info info;
	int status;
	int partner;

	/* Looks at the operand and what the target says about it. */
	operand = &inst->op[position];
	inst_info(ops, inst, &info);

	/* A physical register that the instruction needs must be the one in the operand. */
	if (info.fixed[position] != CG_REG_NONE) {
		if (operand->kind != CG_OPD_REG) {
			zc_error(diag, &inst->loc, "%s: operand %u must be the fixed register %lu", func->name, position, (unsigned long)info.fixed[position]);
			return -1;
		}

		if (operand->u.reg != info.fixed[position]) {
			zc_error(diag, &inst->loc, "%s: operand %u must be the fixed register %lu", func->name, position, (unsigned long)info.fixed[position]);
			return -1;
		}
	}

	/* Two operands that are tied must name the same register. */
	partner = info.tied[position];
	if (partner >= 0) {
		if ((unsigned)partner >= inst->operand_count) {
			zc_error(diag, &inst->loc, "%s: operand %u is tied to an operand that does not exist", func->name, position);
			return -1;
		}

		if (operand->kind != CG_OPD_REG || inst->op[partner].kind != CG_OPD_REG) {
			zc_error(diag, &inst->loc, "%s: operand %u is tied to an operand that is not a register", func->name, position);
			return -1;
		}

		if (operand->u.reg != inst->op[partner].u.reg) {
			zc_error(diag, &inst->loc, "%s: operand %u is tied to an operand of another register", func->name, position);
			return -1;
		}
	}

	/* Each kind of operand has its own rules. */
	switch (operand->kind) {
	case CG_OPD_REG:
		status = verify_register(func, ops, inst, position, operand->u.reg, allocated, diag);
		if (status != 0)
			return -1;
		break;

	case CG_OPD_MEM:
		/* A base and an index register must exist when named. */
		if (operand->u.mem.base != CG_REG_NONE) {
			status = verify_register(func, ops, inst, position, operand->u.mem.base, allocated, diag);
			if (status != 0)
				return -1;
		}

		if (operand->u.mem.index != CG_REG_NONE) {
			status = verify_register(func, ops, inst, position, operand->u.mem.index, allocated, diag);
			if (status != 0)
				return -1;
		}

		/* The scale is one of the four an address can have. */
		if (operand->u.mem.scale != 1 && operand->u.mem.scale != 2 &&
		    operand->u.mem.scale != 4 && operand->u.mem.scale != 8) {
			zc_error(diag, &inst->loc, "%s: operand %u has a scale that is not 1, 2, 4 or 8", func->name, position);
			return -1;
		}

		/* Any index extension must be known and paired with an index register. */
		if (operand->u.mem.extend > CG_MEM_EXT_UXTW) {
			zc_error(diag, &inst->loc, "%s: operand %u has an unknown memory extension", func->name, position);
			return -1;
		}

		if (operand->u.mem.extend != CG_MEM_EXT_NONE && operand->u.mem.index == CG_REG_NONE) {
			zc_error(diag, &inst->loc, "%s: operand %u has a memory extension without an index register", func->name, position);
			return -1;
		}

		/* A frame slot must exist, and none may remain once the frame is laid out. */
		if (operand->u.mem.slot < -1 || operand->u.mem.slot >= (int32_t)cg_slot_count(func)) {
			zc_error(diag, &inst->loc, "%s: operand %u names a frame slot that does not exist", func->name, position);
			return -1;
		}

		if (allocated && operand->u.mem.slot >= 0) {
			zc_error(diag, &inst->loc, "%s: operand %u still names a frame slot after the frame was laid out", func->name, position);
			return -1;
		}
		break;

	case CG_OPD_SYM:
		/* A symbol operand names a symbol: the number is its index plus one, so zero is none. */
		if (operand->u.sym.symbol == 0) {
			zc_error(diag, &inst->loc, "%s: operand %u names no symbol", func->name, position);
			return -1;
		}
		break;

	case CG_OPD_BLOCK:
		/* A block operand names a block of this function. */
		if (operand->u.block >= cg_block_count(func)) {
			zc_error(diag, &inst->loc, "%s: operand %u names a block that does not exist", func->name, position);
			return -1;
		}
		break;

	case CG_OPD_IMM:
	case CG_OPD_NONE:
		/* An immediate or an empty operand has nothing to check. */
		break;
	}

	/* Succeeded: the operand is well formed. */
	return 0;
}

/* One instruction may read at most two virtual registers of one class, or three when address_code collapses a memory operand's base and index. */
static int
verify_class_limit(
	const struct cg_func *func,
	const struct cg_target_ops *ops,
	const struct cg_inst *inst,
	const struct cg_operand_info *info,
	struct zc_diag *diag)
{
	cg_reg seen[CG_MAX_OPERANDS * 2];
	unsigned seen_count;
	unsigned position;
	unsigned seen_number;
	unsigned other_number;
	unsigned same_class_count;
	unsigned reg_class;
	unsigned limit;
	const struct cg_operand *operand;
	cg_reg candidates[2];
	unsigned candidate_count;
	unsigned candidate_number;
	cg_reg reg;
	int already;
	int counts;
	int valid;
	int has_pair_mem;

	/* Collects the distinct virtual registers that need a scratch register: the ones read, the base and index of a memory operand, and the early definitions. */
	seen_count = 0;
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		operand = &inst->op[position];
		candidate_count = 0;
		counts = 0;

		if (operand->kind == CG_OPD_REG) {
			/* A register operand counts when it is read or defined early. */
			if ((info->flags[position] & (CG_USE | CG_EARLY_DEF)) != 0)
				counts = 1;

			if (counts) {
				candidates[0] = operand->u.reg;
				candidate_count = 1;
			}
		} else if (operand->kind == CG_OPD_MEM) {
			/* The base and the index of a memory operand are read. */
			candidates[0] = operand->u.mem.base;
			candidates[1] = operand->u.mem.index;
			candidate_count = 2;
		}

		for (candidate_number = 0;
		     candidate_number < candidate_count;
		     candidate_number++) {
			reg = candidates[candidate_number];

			/* Only virtual registers need a scratch register; one that does not exist was reported already. */
			if (!cg_reg_is_virtual(reg))
				continue;

			valid = register_is_valid(func, reg);
			if (!valid)
				continue;

			/* A register named twice counts once. */
			already = 0;
			for (seen_number = 0;
			     seen_number < seen_count;
			     seen_number++) {
				if (seen[seen_number] == reg)
					already = 1;
			}

			if (already)
				continue;

			seen[seen_count] = reg;
			seen_count++;
		}
	}

	/* Counts the registers of each class and refuses a class past its scratch limit. */
	for (seen_number = 0;
	     seen_number < seen_count;
	     seen_number++) {
		reg_class = cg_vreg_class(func, seen[seen_number]);
		same_class_count = 0;
		for (other_number = 0;
		     other_number < seen_count;
		     other_number++) {
			if (cg_vreg_class(func, seen[other_number]) == reg_class)
				same_class_count++;
		}

		limit = 2;
		if (ops->address_code != NULL) {
			has_pair_mem = 0;
			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				operand = &inst->op[position];
				if (operand->kind != CG_OPD_MEM)
					continue;

				if (!cg_reg_is_virtual(operand->u.mem.base) ||
				    !cg_reg_is_virtual(operand->u.mem.index))
					continue;

				if (!register_is_valid(func, operand->u.mem.base) ||
				    !register_is_valid(func, operand->u.mem.index))
					continue;

				if (operand->u.mem.base == operand->u.mem.index)
					continue;

				if (cg_vreg_class(func, operand->u.mem.base) == reg_class &&
				    cg_vreg_class(func, operand->u.mem.index) == reg_class) {
					has_pair_mem = 1;
					break;
				}
			}

			if (has_pair_mem)
				limit = 3;
		}

		if (same_class_count > limit) {
			zc_error(diag, &inst->loc, "%s: an instruction reads more than two virtual registers of one class", func->name);
			return -1;
		}
	}

	/* Succeeded: spill code can serve every register of the instruction. */
	return 0;
}

/* Checks a terminator: it defines no register, and only the first may read a virtual register. */
static int
verify_terminator(
	const struct cg_func *func,
	const struct cg_inst *inst,
	const struct cg_operand_info *info,
	int is_first,
	struct zc_diag *diag)
{
	unsigned position;
	const struct cg_operand *operand;

	/* A terminator writes no register, so allocation never has to put a store after one. */
	if (info->implicit_defs != NULL && info->implicit_defs[0] != CG_REG_NONE) {
		zc_error(diag, &inst->loc, "%s: a terminator defines a register", func->name);
		return -1;
	}

	if (info->clobbers != NULL && info->clobbers[0] != CG_REG_NONE) {
		zc_error(diag, &inst->loc, "%s: a terminator defines a register", func->name);
		return -1;
	}

	/* Checks the operands of the terminator. */
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		operand = &inst->op[position];

		/* A register operand of a terminator is read only. */
		if (operand->kind == CG_OPD_REG && (info->flags[position] & (CG_DEF | CG_EARLY_DEF)) != 0) {
			zc_error(diag, &inst->loc, "%s: a terminator defines a register", func->name);
			return -1;
		}

		/* Only the first terminator may read a virtual register, so reloads of spilled values sit in front of all of them. */
		if (is_first)
			continue;

		if (operand->kind == CG_OPD_REG && cg_reg_is_virtual(operand->u.reg)) {
			zc_error(diag, &inst->loc, "%s: a terminator after the first reads a virtual register", func->name);
			return -1;
		}

		if (operand->kind == CG_OPD_MEM && (cg_reg_is_virtual(operand->u.mem.base) || cg_reg_is_virtual(operand->u.mem.index))) {
			zc_error(diag, &inst->loc, "%s: a terminator after the first reads a virtual register", func->name);
			return -1;
		}
	}

	/* Succeeded: the terminator keeps to the rules. */
	return 0;
}

/* Checks the terminators, the operands and the register limit of every instruction of one block. */
static int
verify_block(
	const struct cg_func *func,
	const struct cg_target_ops *ops,
	const struct cg_block *block,
	int allocated,
	struct zc_diag *diag)
{
	const struct cg_inst *inst;
	struct cg_operand_info info;
	uint32_t inst_number;
	unsigned position;
	unsigned terminator_count;
	int status;
	int step;

	/* A block holds at least its terminator. */
	if (cg_inst_count(block) == 0) {
		zc_error(diag, NULL, "%s: block %lu has no instruction", func->name, (unsigned long)block->index);
		return -1;
	}

	/* Checks the instructions in order, counting the terminators that sit together at the end. */
	status = 0;
	terminator_count = 0;
	for (inst_number = 0;
	     inst_number < cg_inst_count(block);
	     inst_number++) {
		inst = cg_inst_at(block, inst_number);
		inst_info(ops, inst, &info);

		/* Once a terminator has come, only terminators may follow. */
		if (!info.is_terminator && terminator_count > 0) {
			zc_error(diag, &inst->loc, "%s: block %lu has an instruction after a terminator (instruction %lu)", func->name, (unsigned long)block->index, (unsigned long)inst_number);
			status = -1;
		}

		if (info.is_terminator) {
			step = verify_terminator(func, inst, &info, terminator_count == 0, diag);
			if (step != 0)
				status = -1;

			terminator_count++;
		}

		/* Checks the operands one by one. */
		for (position = 0;
		     position < inst->operand_count;
		     position++) {
			step = verify_operand(func, ops, inst, position, allocated, diag);
			if (step != 0)
				status = -1;
		}

		/* Checks that the instruction needs no more scratch registers than a class can serve. */
		step = verify_class_limit(func, ops, inst, &info, diag);
		if (step != 0)
			status = -1;
	}

	/* The block must end in a terminator. */
	if (terminator_count == 0) {
		zc_error(diag, NULL, "%s: block %lu does not end in a terminator", func->name, (unsigned long)block->index);
		status = -1;
	}

	/* Reports whether the block was faulty. */
	if (status != 0)
		return -1;

	/* Succeeded: the block is well formed. */
	return 0;
}
