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

ZC_STUB_STATIC static struct cg_block *block_alloc(struct cg_func *func);
ZC_STUB_STATIC static int verify_operand(const struct cg_func *func, const struct cg_target_ops *ops, const struct cg_inst *inst, unsigned position, int allocated, struct zc_diag *diag);
ZC_STUB_STATIC static int verify_class_limit(const struct cg_func *func, const struct cg_inst *inst, struct zc_diag *diag);

/*
 * Initializes an empty machine function named name whose small data goes into arena.
 */
void
cg_func_init(
	struct cg_func *func,
	struct zc_arena *arena,
	const char *name)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(arena);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
}

/*
 * Frees a machine function's blocks, instructions and tables.
 */
void
cg_func_free(
	struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
}

/*
 * Appends a new empty block and returns it.
 */
struct cg_block *
cg_block_new(
	struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the block numbered index.
 */
struct cg_block *
cg_block_at(
	const struct cg_func *func,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the number of blocks.
 */
uint32_t
cg_block_count(
	const struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/*
 * Returns a new virtual register of reg_class (numbered from CG_VREG_BASE).
 */
cg_reg
cg_vreg_new(
	struct cg_func *func,
	unsigned reg_class)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(reg_class);

	ZC_STUB();
	return 0;
}

/*
 * Returns the class of a virtual register.
 */
unsigned
cg_vreg_class(
	const struct cg_func *func,
	cg_reg reg)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(reg);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether reg is a virtual register: 1 or 0.
 */
int
cg_reg_is_virtual(
	cg_reg reg)
{
	ZC_UNUSED_PARAMETER(reg);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
	return 0;
}

/*
 * Returns the slot numbered index.
 */
struct cg_slot *
cg_slot_at(
	const struct cg_func *func,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the number of slots.
 */
uint32_t
cg_slot_count(
	const struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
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
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(opcode);
	ZC_UNUSED_PARAMETER(operand_count);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return NULL;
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
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(position);
	ZC_UNUSED_PARAMETER(opcode);
	ZC_UNUSED_PARAMETER(operand_count);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the instruction numbered index of a block.
 */
struct cg_inst *
cg_inst_at(
	const struct cg_block *block,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the number of instructions of a block.
 */
uint32_t
cg_inst_count(
	const struct cg_block *block)
{
	ZC_UNUSED_PARAMETER(block);

	ZC_STUB();
	return 0;
}

/*
 * Returns an empty operand.
 */
struct cg_operand
cg_opd_none(void)
{
	struct cg_operand stub_value;

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/*
 * Returns a register operand accessed with size bytes.
 */
struct cg_operand
cg_opd_reg(
	cg_reg reg,
	unsigned size)
{
	struct cg_operand stub_value;

	ZC_UNUSED_PARAMETER(reg);
	ZC_UNUSED_PARAMETER(size);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/*
 * Returns an immediate operand.
 */
struct cg_operand
cg_opd_imm(
	int64_t value,
	unsigned size)
{
	struct cg_operand stub_value;

	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(size);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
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
	struct cg_operand stub_value;

	ZC_UNUSED_PARAMETER(base);
	ZC_UNUSED_PARAMETER(index);
	ZC_UNUSED_PARAMETER(scale);
	ZC_UNUSED_PARAMETER(disp);
	ZC_UNUSED_PARAMETER(size);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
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
	struct cg_operand stub_value;

	ZC_UNUSED_PARAMETER(slot);
	ZC_UNUSED_PARAMETER(disp);
	ZC_UNUSED_PARAMETER(size);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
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
	struct cg_operand stub_value;

	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(disp);
	ZC_UNUSED_PARAMETER(ref);
	ZC_UNUSED_PARAMETER(size);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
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
	struct cg_operand stub_value;

	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(addend);
	ZC_UNUSED_PARAMETER(ref);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/*
 * Returns a block operand.
 */
struct cg_operand
cg_opd_block(
	uint32_t block)
{
	struct cg_operand stub_value;

	ZC_UNUSED_PARAMETER(block);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/*
 * Fills every block's successors from the successors of all its terminators.
 */
void
cg_func_compute_cfg(
	struct cg_func *func,
	const struct cg_target_ops *ops)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(ops);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(ops);
	ZC_UNUSED_PARAMETER(allocated);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Allocates a block in the function's arena with its instruction and successor vectors. */
ZC_STUB_STATIC static struct cg_block *
block_alloc(
	struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return NULL;
}

/* Checks one operand's kind, register class and allocation state. */
ZC_STUB_STATIC static int
verify_operand(
	const struct cg_func *func,
	const struct cg_target_ops *ops,
	const struct cg_inst *inst,
	unsigned position,
	int allocated,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(ops);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(position);
	ZC_UNUSED_PARAMETER(allocated);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Rule M7. */
ZC_STUB_STATIC static int
verify_class_limit(
	const struct cg_func *func,
	const struct cg_inst *inst,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}
