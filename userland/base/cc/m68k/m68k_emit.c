/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The end of the m68k code generator: the frame of an allocated function
 * (slot offsets from a6, the saves of the callee-saved registers, the
 * prologue and the epilogues), the spill loads and stores, and the Motorola
 * text of a function body.
 *
 * The frame, from the high addresses down:
 *
 *	a6 + 8 ...	the arguments the caller built
 *	a6 + 4		the return address
 *	a6 + 0		the caller's a6
 *	a6 - 4 ...	the saves of d2..d7 and a2..a5 that the function uses,
 *			in register order from the lowest address up (one movem)
 *	...		the slots (IR slots, floating point slots, spill slots)
 *	a7 + 0 ...	the arguments of the calls this function makes
 *
 * Every function has a frame pointer: link sets a6 and reserves the whole
 * frame, and unlk gives it back, so the stack pointer may move (a stack
 * allocation) without disturbing the slots and the saves, which are reached
 * through a6.  A spill store and a spill load are movem of one register: unlike
 * move, movem leaves the condition codes alone, so a spill can sit between the
 * instruction that sets a flag and the one that reads it.  d6, d7, a4 and a5 are
 * the spill scratch registers and are callee-saved, so a function that has a
 * spill slot saves them.
 *
 * A displacement from a6 is 16 bits (the encoder has no base displacement of
 * 32 bits without an index register), so a slot more than 32 KiB below a6 is
 * written as it is and the assembler refuses the line.
 *
 * Every instruction is one line of text: a tab, the mnemonic with its size
 * suffix, a tab and the operands separated by ", ", the source first and the
 * destination last, which is the order of the MIR operands.  What the
 * instruction takes implicitly (the condition of a branch, the destination
 * fp0 of a floating point operation) is written out or left to the mnemonic.
 *
 * The operands of the instructions that are not plain are:
 *	MOVEM mask, memory	stores the registers of the mask (bit 0 is d0, bit 7 is d7,
 *				bit 8 is a0, bit 15 is a7), the lowest-numbered at the lowest address
 *	MOVEM memory, mask	loads them
 *	LINK a6, amount		the amount is negative: the bytes the frame reserves
 *	SP_ADJUST amount	moves a7 by the amount, which is negative to grow the stack
 *	JMP_TABLE memory, n	followed by the JT_TARGET entries it jumps through
 *	FMOVE src, dst		a floating point register on one side, memory (4 single, 8 double) or
 *				a data register (1, 2, 4 byte, integer) or an immediate (long) on the other
 *	FARITH op, src		fp0 = fp0 op src
 *	FNEG			fp0 = -fp0
 *	FCMP src		compares fp0 with src
 *
 * Values referenced: [M68KPRM] 2 (the effective address syntax and the size
 * of each mode), 3.6 Table 3-19 (the condition names of Bcc and Scc), 3.7
 * Table 3-23 (the names of the floating point predicates), 4 (the pages of
 * the instructions named in m68k_emit_inst: operand order, the size each
 * takes and the movem register order).
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "m68k/m68k.h"

/* The size of one saved register and of one word of the frame. */
#define M68K_SAVE_SIZE		4U

/* The alignment of a7 that the frame keeps, and so the largest alignment of a slot. */
#define M68K_FRAME_ALIGN	4U

/* The register-mask bit of the first address register: bits 0..7 are d0..d7 and bits 8..15 are a0..a7. */
#define M68K_MASK_ADDRESS_SHIFT	8U

/* The largest frame a link with a word displacement reserves. */
#define M68K_LINK_WORD_LIMIT	32768

/* The number of floating point predicates: the first 16 do not signal on an unordered compare, the other 16 do. */
#define M68K_FP_PREDICATE_COUNT	32U

/*
 * The names of the data registers, by hardware number.
 */
static const char *const m68k_data_names[8] = {
	"d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7"
};

/*
 * The names of the address registers, by hardware number: a7 is the stack pointer.
 */
static const char *const m68k_address_names[8] = {
	"a0", "a1", "a2", "a3", "a4", "a5", "a6", "sp"
};

/*
 * The names of the floating point registers, by hardware number.
 */
static const char *const m68k_float_names[8] = {
	"fp0", "fp1", "fp2", "fp3", "fp4", "fp5", "fp6", "fp7"
};

/*
 * The condition names by the condition field of Bcc and Scc.
 *
 * Values referenced: [M68KPRM] 3.6 Table 3-19.
 */
static const char *const m68k_condition_names[16] = {
	"t", "f", "hi", "ls", "cc", "cs", "ne", "eq", "vc", "vs", "pl", "mi", "ge", "lt", "gt", "le"
};

/*
 * The floating point predicate names by the predicate number, written after the
 * "fs" of FScc and the "fb" of FBcc.
 *
 * Values referenced: [M68KPRM] 3.7 Table 3-23.
 */
static const char *const m68k_fp_predicate_names[M68K_FP_PREDICATE_COUNT] = {
	"f", "eq", "ogt", "oge", "olt", "ole", "ogl", "or", "un", "ueq", "ugt", "uge", "ult", "ule", "ne", "t",
	"sf", "seq", "gt", "ge", "lt", "le", "gl", "gle", "ngle", "ngl", "nle", "nlt", "nge", "ngt", "sne", "st"
};

/*
 * The floating point arithmetic by the operation number of the FARITH instruction, in the order of
 * M68K_FARITH_ADD, M68K_FARITH_SUB, M68K_FARITH_MUL and M68K_FARITH_DIV.
 */
static const char *const m68k_farith_names[M68K_FARITH_DIV + 1] = {
	"fadd", "fsub", "fmul", "fdiv"
};

/*
 * The names of an integer instruction of two operands by the form it takes: the plain form (an effective
 * address source and a data register or memory destination), the form with an address register destination
 * and the form with an immediate source and a memory destination.  A form the instruction has none of is NULL.
 *
 * Values referenced: [M68KPRM] 4 (ADD, ADDA, ADDI, SUB, SUBA, SUBI, AND, ANDI, OR, ORI, EOR, EORI).
 */
struct m68k_alu_names {
	uint32_t opcode;
	const char *plain;
	const char *address;
	const char *immediate;
};

/*
 * The integer instructions of two operands that have an address and an immediate form.  EOR is written with
 * an immediate source as EORI, since EOR takes a data register as its source.
 */
static const struct m68k_alu_names m68k_alu_table[] = {
	{ M68K_ADD, "add", "adda", "addi" },
	{ M68K_SUB, "sub", "suba", "subi" },
	{ M68K_AND, "and", NULL, "andi" },
	{ M68K_OR, "or", NULL, "ori" },
	{ M68K_EOR, "eor", NULL, "eori" },
	{ 0, NULL, NULL, NULL }
};

static uint32_t m68k_register_mask_bit(cg_reg reg);
static uint32_t m68k_saved_mask(const struct cg_func *func);
static unsigned m68k_mask_count(uint32_t mask);
static int m68k_register_is_named(const struct cg_func *func, cg_reg reg);
static int m68k_operand_names(const struct cg_operand *operand, cg_reg reg);
static int m68k_function_has_spill_slot(const struct cg_func *func);
static int m68k_is_scratch(unsigned reg_class, cg_reg reg);
static uint64_t m68k_layout_slots(struct cg_func *func, uint64_t save_bytes);
static uint64_t m68k_outgoing_area(const struct cg_func *func);
static void m68k_insert_prologue(struct cg_func *func, uint32_t mask, uint64_t save_bytes, uint64_t frame_size);
static void m68k_insert_epilogues(struct cg_func *func, uint32_t mask, uint64_t save_bytes);
static void m68k_resolve_slots(struct cg_func *func, uint64_t outgoing);
static void m68k_emit_inst(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);
static void m68k_emit_alu(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);
static void m68k_emit_float(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);
static void m68k_emit_head(struct zc_buf *out, const char *first, const char *second, const char *suffix);
static void m68k_emit_line0(struct zc_buf *out, const char *name);
static void m68k_emit_line1(const struct cg_func *func, const struct ir_module *module, struct zc_buf *out, const char *first, const char *second, const char *suffix, const struct cg_operand *a);
static void m68k_emit_line2(const struct cg_func *func, const struct ir_module *module, struct zc_buf *out, const char *first, const char *second, const char *suffix, const struct cg_operand *a, const struct cg_operand *b);
static void m68k_emit_operand(const struct cg_func *func, const struct ir_module *module, const struct cg_operand *operand, struct zc_buf *out);
static void m68k_emit_memory(const struct ir_module *module, const struct cg_mem *mem, struct zc_buf *out);
static void m68k_emit_symbol(const struct ir_module *module, uint32_t symbol, int64_t addend, enum cg_sym_ref ref, struct zc_buf *out);
static void m68k_emit_jump_table(const struct cg_func *func, const struct ir_module *module, const struct cg_block *block, size_t first, struct zc_buf *out);
static void m68k_emit_register_list(struct zc_buf *out, uint32_t mask);
static void m68k_emit_register(struct zc_buf *out, cg_reg reg, unsigned size);
static void m68k_emit_number(struct zc_buf *out, int64_t value);
static const char *m68k_size_suffix(unsigned size);
static const char *m68k_float_suffix(const struct cg_operand *operand);
static int m68k_is_address_register(cg_reg reg);
static int m68k_is_float_register(cg_reg reg);
static uint32_t m68k_function_symbol(const struct cg_func *func, const struct ir_module *module);

/*
 * Appends the load or store of a physical register from or to a spill slot.
 *
 * A register moves as one word with movem, which leaves the condition codes
 * alone: a spill store sits right behind the instruction that defined the
 * register and a reload right in front of the one that reads it, and between a
 * compare and its branch, or an add and its add-with-extend, only an instruction
 * that keeps the flags may come.  Loading an address register is movea, which
 * keeps the flags as well.
 */
void
m68k_spill_code(
	struct cg_func *func,
	struct zc_vec *insts,
	cg_reg reg,
	unsigned reg_class,
	int32_t slot,
	int is_load)
{
	struct cg_inst *inst;
	uint32_t mask;

	ZC_UNUSED_PARAMETER(func);

	/* The register as the one-register mask movem takes. */
	mask = m68k_register_mask_bit(reg);

	/* The instruction goes at the end; the allocator puts the list where it belongs. */
	inst = zc_vec_push(insts);
	memset(inst, 0, sizeof(*inst));
	inst->operand_count = 2;

	/* An address register is loaded with movea, which is one word shorter than movem. */
	if (is_load && reg_class == M68K_CLASS_ADDR) {
		inst->opcode = M68K_MOVEA;
		inst->op[0] = cg_opd_slot((uint32_t)slot, 0, 4);
		inst->op[1] = cg_opd_reg(reg, 4);
		return;
	}

	/* A load reads the slot into the register and a store writes the register into the slot. */
	inst->opcode = M68K_MOVEM;
	if (is_load) {
		inst->op[0] = cg_opd_slot((uint32_t)slot, 0, 4);
		inst->op[1] = cg_opd_imm((int64_t)mask, 4);
	} else {
		inst->op[0] = cg_opd_imm((int64_t)mask, 4);
		inst->op[1] = cg_opd_slot((uint32_t)slot, 0, 4);
	}
}

/*
 * Lays out the frame of an allocated function: slots, saves, prologue and epilogues.
 *
 * a6 is the frame pointer of every function.  Below the saved a6 come the
 * saves of the preserved registers the function uses, then the slots, then
 * the arguments of the calls at a7.  The whole is a multiple of 4.
 */
void
m68k_finish_frame(
	struct cg_func *func)
{
	uint32_t mask;
	uint64_t save_bytes;
	uint64_t slots_depth;
	uint64_t outgoing;
	uint64_t frame_size;

	/* Finds the preserved registers the function uses, which the prologue has to save. */
	mask = m68k_saved_mask(func);
	save_bytes = (uint64_t)m68k_mask_count(mask) * M68K_SAVE_SIZE;

	/* Places the slots below the saves and measures the arguments of the calls. */
	slots_depth = m68k_layout_slots(func, save_bytes);
	outgoing = m68k_outgoing_area(func);

	/* The frame is what link reserves: the slots and the saves above the arguments of the calls, a multiple of 4. */
	frame_size = cg_align_up(slots_depth + outgoing, M68K_FRAME_ALIGN);
	if (frame_size > 0x7fffffffUL)
		zc_internal_error(__FILE__, __LINE__, "frame larger than 2 GiB");

	/* Opens the entry block and closes every return. */
	m68k_insert_prologue(func, mask, save_bytes, frame_size);
	m68k_insert_epilogues(func, mask, save_bytes);

	/* Turns the slot operands into a6 offsets and points stack allocations above the arguments. */
	m68k_resolve_slots(func, outgoing);

	/* The stack goes down by the a6 that link saves and by what link reserves. */
	func->frame_size = frame_size + 4;
}

/*
 * Writes one function's body as Motorola assembly: block labels, instructions and jump tables.
 *
 * Every block gets a label, the entry block too.  A table jump is followed in
 * its block by the entries of its table, which are written with it as data.
 */
void
m68k_emit_body(
	const struct cg_func *func,
	const struct ir_module *module,
	struct zc_buf *out)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t func_symbol;
	uint32_t block_number;
	uint32_t inst_number;

	/* The labels are numbered by the symbol of the function. */
	func_symbol = m68k_function_symbol(func, module);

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

			/* A table jump writes its table, which takes the table entries that follow it. */
			if (inst->opcode == M68K_JMP_TABLE) {
				m68k_emit_jump_table(func, module, block, inst_number, out);
				while (inst_number + 1 < cg_inst_count(block) && cg_inst_at(block, inst_number + 1)->opcode == M68K_JT_TARGET)
					inst_number++;

				continue;
			}

			m68k_emit_inst(func, module, inst, out);
		}
	}
}

/*
 * Returns the name of a register accessed with size bytes, without '%'.
 *
 * The data registers are accessed as 1, 2 or 4 bytes and the address registers
 * as 2 or 4; a7 is named sp.  A floating point register has one name whatever
 * the size of the access.  A virtual register has no name.
 */
const char *
m68k_register_name(
	cg_reg reg,
	unsigned size)
{
	/* A data register has no name for a size other than a byte, a word or a long. */
	if (reg >= M68K_D0 && reg <= M68K_D7) {
		if (size != 1 && size != 2 && size != 4)
			zc_internal_error(__FILE__, __LINE__, "data register accessed with an unknown size");

		return m68k_data_names[reg - M68K_D0];
	}

	/* An address register cannot be accessed as a byte. */
	if (reg >= M68K_A0 && reg <= M68K_A7) {
		if (size != 2 && size != 4)
			zc_internal_error(__FILE__, __LINE__, "address register accessed with an unknown size");

		return m68k_address_names[reg - M68K_A0];
	}

	/* The floating point registers hold extended values, so the access size says nothing about the name. */
	if (reg >= M68K_FP0 && reg <= M68K_FP7)
		return m68k_float_names[reg - M68K_FP0];

	/* The control register and the program counter have one name each. */
	if (reg == M68K_FPCR)
		return "fpcr";

	if (reg == M68K_PC)
		return "pc";

	/* A virtual register or none at all is not a register of the machine. */
	zc_internal_error(__FILE__, __LINE__, "register without a name");
	return NULL;
}

/* Returns the bit of a data or address register in the mask of movem: 0 for d0 up to 15 for a7. */
static uint32_t
m68k_register_mask_bit(
	cg_reg reg)
{
	uint32_t number;

	/* The data registers are the low eight bits. */
	if (reg >= M68K_D0 && reg <= M68K_D7) {
		number = (uint32_t)(reg - M68K_D0);
		return (uint32_t)1 << number;
	}

	/* The address registers are the next eight. */
	if (reg >= M68K_A0 && reg <= M68K_A7) {
		number = (uint32_t)(reg - M68K_A0) + M68K_MASK_ADDRESS_SHIFT;
		return (uint32_t)1 << number;
	}

	/* No other register is spilled or saved. */
	zc_internal_error(__FILE__, __LINE__, "register that movem cannot save");
	return 0;
}

/*
 * Returns the mask of the callee-saved registers the function uses.
 *
 * A register is used when the allocation gave it to a virtual register, when
 * an instruction names it (a fixed register the lowering wrote), or, for the
 * scratch registers, when the function has a spill slot: every spill uses them.
 */
static uint32_t
m68k_saved_mask(
	const struct cg_func *func)
{
	uint64_t callee_saved;
	uint64_t bit;
	unsigned reg_class;
	uint32_t mask;
	int has_spill;
	int used;
	int scratch;
	int named;
	cg_reg reg;

	has_spill = m68k_function_has_spill_slot(func);

	/* Takes each preserved register that is used, from d0 up and then from a0 up. */
	mask = 0;
	for (reg = M68K_D0;
	     reg <= M68K_A7;
	     reg++) {
		/* The registers a call preserves are the ones the classes name, so the list and the allocator agree. */
		reg_class = M68K_CLASS_DATA;
		if (reg >= M68K_A0)
			reg_class = M68K_CLASS_ADDR;

		callee_saved = m68k_cg_target_ops.classes[reg_class].callee_saved;
		bit = (uint64_t)1 << reg;
		if ((callee_saved & bit) == 0)
			continue;

		/* The allocation records the registers it gave out. */
		used = 0;
		if ((func->used_callee_saved & bit) != 0)
			used = 1;

		/* The scratch registers are used by every spill. */
		scratch = m68k_is_scratch(reg_class, reg);
		if (has_spill && scratch)
			used = 1;

		/* A register the lowering fixed is named by an instruction. */
		if (!used) {
			named = m68k_register_is_named(func, reg);
			used = named;
		}

		if (!used)
			continue;

		mask |= m68k_register_mask_bit(reg);
	}

	/* Succeeded: the registers the prologue saves. */
	return mask;
}

/* Returns how many registers a mask names. */
static unsigned
m68k_mask_count(
	uint32_t mask)
{
	unsigned count;

	/* Counts the set bits one at a time. */
	count = 0;
	while (mask != 0) {
		count += (unsigned)(mask & 1U);
		mask = mask >> 1;
	}

	/* Succeeded: the number of registers. */
	return count;
}

/* Tells whether a register is one of the two spill scratch registers of its class: 1 or 0. */
static int
m68k_is_scratch(
	unsigned reg_class,
	cg_reg reg)
{
	const cg_reg *scratch;
	unsigned number;

	/* Looks through the class's list of scratch registers, which ends with CG_REG_NONE. */
	scratch = m68k_cg_target_ops.classes[reg_class].scratch;
	for (number = 0;
	     scratch[number] != CG_REG_NONE;
	     number++) {
		if (scratch[number] == reg)
			return 1;
	}

	/* It is not one of them. */
	return 0;
}

/* Tells whether an instruction of the function names the register, as an operand or in a memory operand: 1 or 0. */
static int
m68k_register_is_named(
	const struct cg_func *func,
	cg_reg reg)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;
	int names;

	/* Looks at every operand of every instruction. */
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
				names = m68k_operand_names(&inst->op[position], reg);
				if (names)
					return 1;
			}
		}
	}

	/* No instruction names it. */
	return 0;
}

/* Tells whether an operand is the register or a memory operand with it as base or index: 1 or 0. */
static int
m68k_operand_names(
	const struct cg_operand *operand,
	cg_reg reg)
{
	/* A register operand is the register or not. */
	if (operand->kind == CG_OPD_REG) {
		if (operand->u.reg == reg)
			return 1;

		return 0;
	}

	/* A memory operand names it by its base or its index. */
	if (operand->kind == CG_OPD_MEM) {
		if (operand->u.mem.base == reg)
			return 1;

		if (operand->u.mem.index == reg)
			return 1;
	}

	/* Anything else names no register. */
	return 0;
}

/* Tells whether the function has a slot the allocation made for a spilled register: 1 or 0. */
static int
m68k_function_has_spill_slot(
	const struct cg_func *func)
{
	uint32_t slot_number;

	/* Looks at each slot's mark. */
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		if (cg_slot_at(func, slot_number)->is_spill)
			return 1;
	}

	/* No spill. */
	return 0;
}

/*
 * Assigns slot offsets from a6 below the callee-saved saves and returns how far the lowest slot byte is below a6.
 *
 * The slots are placed as cg_frame_assign orders them, from the lowest address up, and the whole area is lowered
 * until its start keeps the largest alignment.  a6 is a multiple of 2 and no more is known of it (a caller built
 * by another compiler keeps a7 only to 2), so a slot aligned to more than 4 cannot be honoured here: the selection
 * gives such a slot room to round its address up and lays it out aligned to 4.
 */
static uint64_t
m68k_layout_slots(
	struct cg_func *func,
	uint64_t save_bytes)
{
	struct cg_slot *slot;
	uint64_t area_end;
	uint64_t depth;
	uint32_t slot_number;
	unsigned max_align;

	/* Places the slots upward from the lowest address of the area. */
	area_end = cg_frame_assign(func, 0, &max_align);

	/* A larger alignment than the frame keeps must have been taken care of by the selection. */
	if (max_align > M68K_FRAME_ALIGN)
		zc_internal_error(__FILE__, __LINE__, "frame slot aligned to more than 4 bytes was not rounded by the selection");

	/* The area ends where the saves begin, so its start is that far below a6, rounded so that every offset keeps its alignment. */
	depth = cg_align_up(save_bytes + area_end, M68K_FRAME_ALIGN);

	/* Turns each offset from the start of the area into an offset from a6. */
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		slot = cg_slot_at(func, slot_number);

		/* A slot of size zero has no place in the frame. */
		if (slot->size == 0)
			continue;

		slot->offset = slot->offset - (int64_t)depth;
	}

	/* Succeeded: the distance from a6 to the lowest slot byte. */
	return depth;
}

/* Returns the size of the outgoing argument area of the function's calls. */
static uint64_t
m68k_outgoing_area(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint64_t largest;
	uint64_t stack_bytes;
	uint32_t block_number;
	uint32_t inst_number;

	/* Looks at every call, since each one builds its arguments at a7. */
	largest = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode != M68K_JSR)
				continue;

			/* The second operand is the size of the argument area of the call. */
			stack_bytes = (uint64_t)inst->op[1].u.imm;
			if (stack_bytes > largest)
				largest = stack_bytes;
		}
	}

	/* Succeeded: the largest argument area of any call. */
	return largest;
}

/* Inserts the prologue: link reserves the frame and sets a6, then movem saves the registers. */
static void
m68k_insert_prologue(
	struct cg_func *func,
	uint32_t mask,
	uint64_t save_bytes,
	uint64_t frame_size)
{
	struct cg_block *block;
	struct cg_inst *inst;

	/* The entry block opens with the frame pointer chain; the amount is negative since the frame grows down. */
	block = cg_block_at(func, 0);
	inst = cg_insert(block, 0, M68K_LINK, 2, NULL);
	inst->op[0] = cg_opd_reg(M68K_A6, 4);
	inst->op[1] = cg_opd_imm(-(int64_t)frame_size, 4);

	/* A function that uses none of the preserved registers has nothing to save. */
	if (mask == 0)
		return;

	/* Saves the registers just below the saved a6, the lowest-numbered at the lowest address. */
	inst = cg_insert(block, 1, M68K_MOVEM, 2, NULL);
	inst->op[0] = cg_opd_imm((int64_t)mask, 4);
	inst->op[1] = cg_opd_mem(M68K_A6, CG_REG_NONE, 1, -(int64_t)save_bytes, 4);
}

/* Inserts an epilogue before every return: the saved registers come back and unlk gives the frame up. */
static void
m68k_insert_epilogues(
	struct cg_func *func,
	uint32_t mask,
	uint64_t save_bytes)
{
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t position;

	/* Visits every block, since any of them may return. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode != M68K_RTS)
				continue;

			/* Restores the preserved registers from their saves. */
			position = inst_number;
			if (mask != 0) {
				inst = cg_insert(block, position, M68K_MOVEM, 2, NULL);
				inst->op[0] = cg_opd_mem(M68K_A6, CG_REG_NONE, 1, -(int64_t)save_bytes, 4);
				inst->op[1] = cg_opd_imm((int64_t)mask, 4);
				position++;
			}

			/* Drops the frame: a7 returns to a6, which is then restored from the stack. */
			inst = cg_insert(block, position, M68K_UNLK, 1, NULL);
			inst->op[0] = cg_opd_reg(M68K_A6, 4);
			position++;

			/* The return itself is now at position; the loop moves on past it. */
			inst_number = position;
		}
	}
}

/* Rewrites slot operands to a6-relative addresses and turns each stack allocation into a copy of a7 above the arguments. */
static void
m68k_resolve_slots(
	struct cg_func *func,
	uint64_t outgoing)
{
	struct cg_block *block;
	struct cg_inst *inst;
	struct cg_inst *add;
	struct cg_operand destination;
	uint32_t block_number;
	uint32_t inst_number;

	/* Every slot is reached from a6, whose distance to the slots does not change when a7 moves. */
	cg_frame_resolve_slots(func, M68K_A6, 0);

	/* Visits every instruction for the stack allocations. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode != M68K_ALLOCA_ADDR)
				continue;

			/* The allocated block starts at a7 above the outgoing arguments, which are built at a7 itself. */
			destination = inst->op[0];
			inst->opcode = M68K_MOVE;
			inst->operand_count = 2;
			inst->op[0] = cg_opd_reg(M68K_A7, 4);
			inst->op[1] = destination;

			if (outgoing == 0)
				continue;

			add = cg_insert(block, inst_number + 1, M68K_ADD, 2, NULL);
			add->op[0] = cg_opd_imm((int64_t)outgoing, 4);
			add->op[1] = destination;
			inst_number++;
		}
	}
}

/* Returns the 0-based index of the function's symbol in the module, which numbers its labels. */
static uint32_t
m68k_function_symbol(
	const struct cg_func *func,
	const struct ir_module *module)
{
	uint32_t func_symbol;

	/* A function that is not in the module has no labels. */
	func_symbol = ir_symbol_find(module, func->name);
	if (func_symbol == IR_NONE)
		zc_internal_error(__FILE__, __LINE__, "function without a symbol");

	/* Succeeded: the symbol of the function. */
	return func_symbol;
}

/* Writes one instruction line. */
static void
m68k_emit_inst(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const struct cg_operand *destination;
	const char *name;
	const char *suffix;
	uint32_t func_symbol;
	int is_address;
	int is_register;
	unsigned condition;

	/* The jump table and its entries are written together by the body. */
	if (inst->opcode == M68K_JT_TARGET || inst->opcode == M68K_JMP_TABLE)
		zc_internal_error(__FILE__, __LINE__, "table jump written as a plain instruction");

	/* A stack allocation has to be turned into an address by the frame layout first. */
	if (inst->opcode == M68K_ALLOCA_ADDR)
		zc_internal_error(__FILE__, __LINE__, "stack allocation address left after frame layout");

	/* Picks the line by the opcode. */
	switch (inst->opcode) {
	case M68K_MOVE:
		/* A copy into an address register is movea; the size is the destination's. */
		destination = &inst->op[1];
		is_address = 0;
		if (destination->kind == CG_OPD_REG)
			is_address = m68k_is_address_register(destination->u.reg);

		name = "move";
		if (is_address)
			name = "movea";

		m68k_emit_line2(func, module, out, name, NULL, m68k_size_suffix(destination->size), &inst->op[0], &inst->op[1]);
		break;

	case M68K_MOVEA:
		/* A word source is sign extended to the long the register holds. */
		suffix = "l";
		if ((inst->op[0].kind == CG_OPD_REG || inst->op[0].kind == CG_OPD_MEM) && inst->op[0].size == 2)
			suffix = "w";

		m68k_emit_line2(func, module, out, "movea", NULL, suffix, &inst->op[0], &inst->op[1]);
		break;

	case M68K_MOVEQ:
		/* The constant is sign extended to a long. */
		m68k_emit_line2(func, module, out, "moveq", NULL, NULL, &inst->op[0], &inst->op[1]);
		break;

	case M68K_LEA:
		/* The address of a memory operand; with an immediate, the address of a jump table. */
		if (inst->op[0].kind == CG_OPD_IMM) {
			func_symbol = m68k_function_symbol(func, module);
			zc_buf_puts(out, "\tlea\t");
			cg_emit_local_label(module, func_symbol, 'j', (uint32_t)inst->op[0].u.imm, out);
			zc_buf_puts(out, ", ");
			m68k_emit_operand(func, module, &inst->op[1], out);
			zc_buf_putc(out, '\n');
		} else {
			m68k_emit_line2(func, module, out, "lea", NULL, NULL, &inst->op[0], &inst->op[1]);
		}

		break;

	case M68K_PEA:
		m68k_emit_line1(func, module, out, "pea", NULL, NULL, &inst->op[0]);
		break;

	case M68K_CLR:
		m68k_emit_line1(func, module, out, "clr", NULL, m68k_size_suffix(inst->op[0].size), &inst->op[0]);
		break;

	case M68K_ADD:
	case M68K_SUB:
	case M68K_AND:
	case M68K_OR:
	case M68K_EOR:
		m68k_emit_alu(func, module, inst, out);
		break;

	case M68K_ADDX:
		m68k_emit_line2(func, module, out, "addx", NULL, m68k_size_suffix(inst->op[1].size), &inst->op[0], &inst->op[1]);
		break;

	case M68K_SUBX:
		m68k_emit_line2(func, module, out, "subx", NULL, m68k_size_suffix(inst->op[1].size), &inst->op[0], &inst->op[1]);
		break;

	case M68K_NOT:
		m68k_emit_line1(func, module, out, "not", NULL, m68k_size_suffix(inst->op[0].size), &inst->op[0]);
		break;

	case M68K_NEG:
		m68k_emit_line1(func, module, out, "neg", NULL, m68k_size_suffix(inst->op[0].size), &inst->op[0]);
		break;

	case M68K_NEGX:
		m68k_emit_line1(func, module, out, "negx", NULL, m68k_size_suffix(inst->op[0].size), &inst->op[0]);
		break;

	case M68K_EXT:
		m68k_emit_line1(func, module, out, "ext", NULL, m68k_size_suffix(inst->op[0].size), &inst->op[0]);
		break;

	case M68K_EXTB:
		m68k_emit_line1(func, module, out, "extb", NULL, "l", &inst->op[0]);
		break;

	case M68K_SWAP:
		m68k_emit_line1(func, module, out, "swap", NULL, NULL, &inst->op[0]);
		break;

	case M68K_MULS:
		m68k_emit_line2(func, module, out, "muls", NULL, "l", &inst->op[0], &inst->op[1]);
		break;

	case M68K_MULU:
		m68k_emit_line2(func, module, out, "mulu", NULL, "l", &inst->op[0], &inst->op[1]);
		break;

	case M68K_DIVS:
		m68k_emit_line2(func, module, out, "divs", NULL, "l", &inst->op[0], &inst->op[1]);
		break;

	case M68K_DIVU:
		m68k_emit_line2(func, module, out, "divu", NULL, "l", &inst->op[0], &inst->op[1]);
		break;

	case M68K_DIVSL:
	case M68K_DIVUL:
		/* The remainder register and the quotient register are written as a pair, the remainder first. */
		name = "divsl";
		if (inst->opcode == M68K_DIVUL)
			name = "divul";

		m68k_emit_head(out, name, NULL, "l");
		zc_buf_putc(out, '\t');
		m68k_emit_operand(func, module, &inst->op[0], out);
		zc_buf_puts(out, ", ");
		m68k_emit_operand(func, module, &inst->op[1], out);
		zc_buf_putc(out, ':');
		m68k_emit_operand(func, module, &inst->op[2], out);
		zc_buf_putc(out, '\n');
		break;

	case M68K_LSL:
		m68k_emit_line2(func, module, out, "lsl", NULL, m68k_size_suffix(inst->op[1].size), &inst->op[0], &inst->op[1]);
		break;

	case M68K_LSR:
		m68k_emit_line2(func, module, out, "lsr", NULL, m68k_size_suffix(inst->op[1].size), &inst->op[0], &inst->op[1]);
		break;

	case M68K_ASR:
		m68k_emit_line2(func, module, out, "asr", NULL, m68k_size_suffix(inst->op[1].size), &inst->op[0], &inst->op[1]);
		break;

	case M68K_CMP:
		/* A compare with an address register is cmpa, and one of memory with an immediate is cmpi. */
		destination = &inst->op[1];
		is_address = 0;
		is_register = 0;
		if (destination->kind == CG_OPD_REG) {
			is_register = 1;
			is_address = m68k_is_address_register(destination->u.reg);
		}

		name = "cmp";
		if (is_address)
			name = "cmpa";
		else if (!is_register && inst->op[0].kind == CG_OPD_IMM)
			name = "cmpi";

		m68k_emit_line2(func, module, out, name, NULL, m68k_size_suffix(destination->size), &inst->op[0], &inst->op[1]);
		break;

	case M68K_CMPA:
		/* A compare with an address register, in the form the lowering may write for it. */
		m68k_emit_line2(func, module, out, "cmpa", NULL, m68k_size_suffix(inst->op[1].size), &inst->op[0], &inst->op[1]);
		break;

	case M68K_TST:
		m68k_emit_line1(func, module, out, "tst", NULL, m68k_size_suffix(inst->op[0].size), &inst->op[0]);
		break;

	case M68K_SCC:
		/* Sets the byte to 0xff or 0 by the condition, which is part of the mnemonic. */
		condition = (unsigned)inst->op[0].u.imm & 15U;
		m68k_emit_line1(func, module, out, "s", m68k_condition_names[condition], NULL, &inst->op[1]);
		break;

	case M68K_BCC:
		/* The condition is in the mnemonic and the target is the second operand. */
		condition = (unsigned)inst->op[0].u.imm & 15U;
		if (condition == M68K_CC_T || condition == M68K_CC_F)
			zc_internal_error(__FILE__, __LINE__, "branch condition without a mnemonic");

		m68k_emit_line1(func, module, out, "b", m68k_condition_names[condition], "l", &inst->op[1]);
		break;

	case M68K_BRA:
		m68k_emit_line1(func, module, out, "bra", NULL, "l", &inst->op[0]);
		break;

	case M68K_BSR:
		m68k_emit_line1(func, module, out, "bsr", NULL, "l", &inst->op[0]);
		break;

	case M68K_JSR:
		/* The call that reads the thread pointer names a function no symbol of the module stands for: a memory operand of no symbol and the local-exec kind. */
		if (inst->op[0].kind == CG_OPD_MEM && inst->op[0].u.mem.symbol == 0 && inst->op[0].u.mem.ref == CG_REF_TLS_LE) {
			zc_buf_puts(out, "\tjsr\t__m68k_read_tp\n");
			break;
		}

		/* The target is a symbol written as an address, or an address register's memory. */
		m68k_emit_line1(func, module, out, "jsr", NULL, NULL, &inst->op[0]);
		break;

	case M68K_RTS:
		m68k_emit_line0(out, "rts");
		break;

	case M68K_ILLEGAL:
		m68k_emit_line0(out, "illegal");
		break;

	case M68K_LINK:
		/* A frame of up to 32 KiB takes the word form and a larger one the long form. */
		suffix = "w";
		if (inst->op[1].u.imm < -(int64_t)M68K_LINK_WORD_LIMIT)
			suffix = "l";

		m68k_emit_line2(func, module, out, "link", NULL, suffix, &inst->op[0], &inst->op[1]);
		break;

	case M68K_UNLK:
		m68k_emit_line1(func, module, out, "unlk", NULL, NULL, &inst->op[0]);
		break;

	case M68K_MOVEM:
		/* The register mask is on the register side of the transfer, as a list. */
		m68k_emit_head(out, "movem", NULL, "l");
		zc_buf_putc(out, '\t');
		if (inst->op[0].kind == CG_OPD_IMM) {
			m68k_emit_register_list(out, (uint32_t)inst->op[0].u.imm);
			zc_buf_puts(out, ", ");
			m68k_emit_operand(func, module, &inst->op[1], out);
		} else {
			m68k_emit_operand(func, module, &inst->op[0], out);
			zc_buf_puts(out, ", ");
			m68k_emit_register_list(out, (uint32_t)inst->op[1].u.imm);
		}

		zc_buf_putc(out, '\n');
		break;

	case M68K_SP_ADJUST:
		/* The stack grows down: a negative amount is a subtract and the rest an add, neither of which sets flags. */
		if (inst->op[0].u.imm < 0) {
			zc_buf_puts(out, "\tsuba.l\t#");
			m68k_emit_number(out, -inst->op[0].u.imm);
		} else {
			zc_buf_puts(out, "\tadda.l\t#");
			m68k_emit_number(out, inst->op[0].u.imm);
		}

		zc_buf_puts(out, ", %sp\n");
		break;

	case M68K_FMOVE:
	case M68K_FMOVE_FPCR:
	case M68K_FARITH:
	case M68K_FNEG:
	case M68K_FCMP:
	case M68K_FBCC:
	case M68K_FSCC:
		m68k_emit_float(func, module, inst, out);
		break;

	case M68K_CAS:
		/* The register compared, the register stored, and the memory they act on. */
		m68k_emit_head(out, "cas", NULL, m68k_size_suffix(inst->op[0].size));
		zc_buf_putc(out, '\t');
		m68k_emit_operand(func, module, &inst->op[0], out);
		zc_buf_puts(out, ", ");
		m68k_emit_operand(func, module, &inst->op[1], out);
		zc_buf_puts(out, ", ");
		m68k_emit_operand(func, module, &inst->op[2], out);
		zc_buf_putc(out, '\n');
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "opcode without a mnemonic");
		break;
	}
}

/*
 * Writes an integer instruction of two operands that has an address and an immediate form.
 *
 * ADD and SUB with an address register as the destination are adda and suba, which leave the flags alone; an
 * immediate source with a memory destination, and the immediate source of EOR, use the immediate instruction.
 */
static void
m68k_emit_alu(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const struct m68k_alu_names *row;
	const struct cg_operand *source;
	const struct cg_operand *destination;
	const char *name;
	unsigned number;
	int is_address;
	int is_memory;
	int is_immediate;

	/* Finds the names of the instruction. */
	row = NULL;
	for (number = 0;
	     m68k_alu_table[number].plain != NULL;
	     number++) {
		if (m68k_alu_table[number].opcode == inst->opcode)
			row = &m68k_alu_table[number];
	}

	if (row == NULL)
		zc_internal_error(__FILE__, __LINE__, "opcode without an arithmetic name");

	/* Looks at what the operands are. */
	source = &inst->op[0];
	destination = &inst->op[1];
	is_address = 0;
	if (destination->kind == CG_OPD_REG)
		is_address = m68k_is_address_register(destination->u.reg);

	is_memory = 0;
	if (destination->kind == CG_OPD_MEM)
		is_memory = 1;

	is_immediate = 0;
	if (source->kind == CG_OPD_IMM)
		is_immediate = 1;

	/* An address register destination takes the address form, which the logical instructions do not have. */
	name = row->plain;
	if (is_address) {
		name = row->address;
		if (name == NULL)
			zc_internal_error(__FILE__, __LINE__, "address register destination of a logical instruction");
	} else if (is_immediate && (is_memory || inst->opcode == M68K_EOR)) {
		name = row->immediate;
	}

	m68k_emit_line2(func, module, out, name, NULL, m68k_size_suffix(destination->size), source, destination);
}

/*
 * Writes a floating point instruction.
 *
 * The size suffix is the format of the operand that is not a floating point register: single and double
 * for memory, byte, word and long for a data register, long for an immediate, and extended between two
 * floating point registers.  fp0 is implicit in the arithmetic, the negation and the compare.
 */
static void
m68k_emit_float(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const struct cg_operand *other;
	const char *suffix;
	unsigned operation;
	unsigned predicate;
	int first_is_float;

	/* Picks the line by the opcode. */
	switch (inst->opcode) {
	case M68K_FMOVE:
		/* The format is that of the side that is not a floating point register; two of them move extended. */
		first_is_float = 0;
		if (inst->op[0].kind == CG_OPD_REG)
			first_is_float = m68k_is_float_register(inst->op[0].u.reg);

		other = &inst->op[0];
		if (first_is_float)
			other = &inst->op[1];

		suffix = m68k_float_suffix(other);
		m68k_emit_line2(func, module, out, "fmove", NULL, suffix, &inst->op[0], &inst->op[1]);
		break;

	case M68K_FMOVE_FPCR:
		/* The control register moves as a long to or from a data register. */
		m68k_emit_line2(func, module, out, "fmove", NULL, "l", &inst->op[0], &inst->op[1]);
		break;

	case M68K_FARITH:
		/* fp0 = fp0 op source, the operation being the immediate. */
		if (inst->op[0].u.imm < 0 || inst->op[0].u.imm > (int64_t)M68K_FARITH_DIV)
			zc_internal_error(__FILE__, __LINE__, "unknown floating point operation");

		operation = (unsigned)inst->op[0].u.imm;
		suffix = m68k_float_suffix(&inst->op[1]);
		m68k_emit_head(out, m68k_farith_names[operation], NULL, suffix);
		zc_buf_putc(out, '\t');
		m68k_emit_operand(func, module, &inst->op[1], out);
		zc_buf_puts(out, ", %fp0\n");
		break;

	case M68K_FNEG:
		/* The sign of fp0 is flipped in place. */
		zc_buf_puts(out, "\tfneg.x\t%fp0, %fp0\n");
		break;

	case M68K_FCMP:
		/* Compares fp0 with the source, which sets the floating point condition codes. */
		suffix = m68k_float_suffix(&inst->op[0]);
		m68k_emit_head(out, "fcmp", NULL, suffix);
		zc_buf_putc(out, '\t');
		m68k_emit_operand(func, module, &inst->op[0], out);
		zc_buf_puts(out, ", %fp0\n");
		break;

	case M68K_FSCC:
		/* Sets the byte to 0xff or 0 by the predicate, which is part of the mnemonic. */
		if (inst->op[0].u.imm < 0 || inst->op[0].u.imm >= (int64_t)M68K_FP_PREDICATE_COUNT)
			zc_internal_error(__FILE__, __LINE__, "unknown floating point predicate");

		predicate = (unsigned)inst->op[0].u.imm;
		m68k_emit_line1(func, module, out, "fs", m68k_fp_predicate_names[predicate], NULL, &inst->op[1]);
		break;

	case M68K_FBCC:
		/* The predicate is in the mnemonic and the target is the second operand. */
		if (inst->op[0].u.imm < 0 || inst->op[0].u.imm >= (int64_t)M68K_FP_PREDICATE_COUNT)
			zc_internal_error(__FILE__, __LINE__, "unknown floating point predicate");

		predicate = (unsigned)inst->op[0].u.imm;
		m68k_emit_line1(func, module, out, "fb", m68k_fp_predicate_names[predicate], "l", &inst->op[1]);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "opcode is not a floating point instruction");
		break;
	}
}

/* Writes the start of a line: a tab, the mnemonic made of up to two parts, and the size suffix after a dot. */
static void
m68k_emit_head(
	struct zc_buf *out,
	const char *first,
	const char *second,
	const char *suffix)
{
	/* The mnemonic is the first part with the second after it, as in "b" and "eq". */
	zc_buf_putc(out, '\t');
	zc_buf_puts(out, first);
	if (second != NULL)
		zc_buf_puts(out, second);

	/* The suffix names the size of the access. */
	if (suffix != NULL) {
		zc_buf_putc(out, '.');
		zc_buf_puts(out, suffix);
	}
}

/* Writes a line of an instruction that has no operand. */
static void
m68k_emit_line0(
	struct zc_buf *out,
	const char *name)
{
	/* The mnemonic alone. */
	zc_buf_putc(out, '\t');
	zc_buf_puts(out, name);
	zc_buf_putc(out, '\n');
}

/* Writes a line of an instruction that has one operand. */
static void
m68k_emit_line1(
	const struct cg_func *func,
	const struct ir_module *module,
	struct zc_buf *out,
	const char *first,
	const char *second,
	const char *suffix,
	const struct cg_operand *a)
{
	/* The mnemonic, a tab and the operand. */
	m68k_emit_head(out, first, second, suffix);
	zc_buf_putc(out, '\t');
	m68k_emit_operand(func, module, a, out);
	zc_buf_putc(out, '\n');
}

/* Writes a line of an instruction that has two operands, the source first. */
static void
m68k_emit_line2(
	const struct cg_func *func,
	const struct ir_module *module,
	struct zc_buf *out,
	const char *first,
	const char *second,
	const char *suffix,
	const struct cg_operand *a,
	const struct cg_operand *b)
{
	/* The mnemonic, a tab and the operands separated by a comma. */
	m68k_emit_head(out, first, second, suffix);
	zc_buf_putc(out, '\t');
	m68k_emit_operand(func, module, a, out);
	zc_buf_puts(out, ", ");
	m68k_emit_operand(func, module, b, out);
	zc_buf_putc(out, '\n');
}

/* Writes one operand in Motorola form. */
static void
m68k_emit_operand(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_operand *operand,
	struct zc_buf *out)
{
	uint32_t func_symbol;

	/* Picks the form by the kind of operand. */
	switch (operand->kind) {
	case CG_OPD_REG:
		m68k_emit_register(out, operand->u.reg, operand->size);
		break;

	case CG_OPD_IMM:
		zc_buf_putc(out, '#');
		m68k_emit_number(out, operand->u.imm);
		break;

	case CG_OPD_MEM:
		m68k_emit_memory(module, &operand->u.mem, out);
		break;

	case CG_OPD_SYM:
		/* The address of a symbol used as a value is an immediate; a call target is the symbol itself. */
		if (operand->u.sym.ref != CG_REF_CALL)
			zc_buf_putc(out, '#');

		m68k_emit_symbol(module, operand->u.sym.symbol, operand->u.sym.addend, operand->u.sym.ref, out);
		break;

	case CG_OPD_BLOCK:
		/* The label of a block is numbered by the symbol of the function that owns it. */
		func_symbol = m68k_function_symbol(func, module);
		cg_emit_block_label(module, func_symbol, operand->u.block, out);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "empty operand written");
		break;
	}
}

/*
 * Writes a memory operand in Motorola form.
 *
 * A base register alone is (an) and with a displacement d(an); a base and an index make the indexed form
 * (d,an,xn.l*scale), whose scale is always written.  An operand with no register is an absolute address, and
 * a symbol is an absolute address too; a symbol with a base register is the displacement of that base.
 */
static void
m68k_emit_memory(
	const struct ir_module *module,
	const struct cg_mem *mem,
	struct zc_buf *out)
{
	int has_base;
	int has_index;

	/* A frame slot has to be an a6 offset by now. */
	if (mem->slot >= 0)
		zc_internal_error(__FILE__, __LINE__, "frame slot left after frame layout");

	has_base = 0;
	if (mem->base != CG_REG_NONE)
		has_base = 1;

	has_index = 0;
	if (mem->index != CG_REG_NONE)
		has_index = 1;

	/* An index needs the base: the encoder has no index without one. */
	if (has_index && !has_base)
		zc_internal_error(__FILE__, __LINE__, "index register without a base register");

	/* Writes the part before the base register: a symbol or a displacement, and the opening parenthesis. */
	if (mem->symbol != 0) {
		/* A symbol is an absolute address with its displacement as an addend. */
		if (mem->ref != CG_REF_PCREL)
			zc_internal_error(__FILE__, __LINE__, "symbol memory with a reference kind that has no text");

		if (!has_base) {
			m68k_emit_symbol(module, mem->symbol, mem->disp, mem->ref, out);
			return;
		}

		zc_buf_putc(out, '(');
		m68k_emit_symbol(module, mem->symbol, mem->disp, mem->ref, out);
		zc_buf_putc(out, ',');
	} else if (!has_base) {
		/* An address with no register is the number alone. */
		m68k_emit_number(out, mem->disp);
		return;
	} else if (has_index) {
		/* The indexed form always has its displacement. */
		zc_buf_putc(out, '(');
		m68k_emit_number(out, mem->disp);
		zc_buf_putc(out, ',');
	} else if (mem->disp == 0) {
		/* The displacement is left out when it is zero. */
		zc_buf_puts(out, "(%");
		zc_buf_puts(out, m68k_register_name(mem->base, 4));
		zc_buf_putc(out, ')');
		return;
	} else {
		m68k_emit_number(out, mem->disp);
		zc_buf_putc(out, '(');
	}

	/* The base register, then the index with its scale. */
	zc_buf_putc(out, '%');
	zc_buf_puts(out, m68k_register_name(mem->base, 4));
	if (has_index) {
		zc_buf_puts(out, ",%");
		zc_buf_puts(out, m68k_register_name(mem->index, 4));
		zc_buf_printf(out, ".l*%u", mem->scale);
	}

	zc_buf_putc(out, ')');
}

/* Writes a symbol reference with its addend. */
static void
m68k_emit_symbol(
	const struct ir_module *module,
	uint32_t symbol,
	int64_t addend,
	enum cg_sym_ref ref,
	struct zc_buf *out)
{
	/* The name of the symbol comes first. */
	cg_emit_symbol_name(module, symbol, out);

	/* Only a direct reference, a call and a local-exec offset have text. */
	if (ref != CG_REF_PCREL && ref != CG_REF_CALL && ref != CG_REF_TLS_LE)
		zc_internal_error(__FILE__, __LINE__, "symbol reference kind that has no text");

	/* The offset from the thread pointer has its modifier before the addend: the assembler reads symbol@TLSLE+offset. */
	if (ref == CG_REF_TLS_LE)
		zc_buf_puts(out, "@TLSLE");

	/* A nonzero addend follows with its sign. */
	if (addend > 0) {
		zc_buf_putc(out, '+');
		m68k_emit_number(out, addend);
	} else if (addend < 0) {
		m68k_emit_number(out, addend);
	}
}

/*
 * Writes the jump table that follows a table jump.
 *
 * The jump adds the entry the index selects to the address of the table, so
 * each entry is the distance from the start of the table to its block.  The
 * table is aligned to 4 for the long entries; the padding is a nop word, which
 * an executable section fills with, so it has to be a multiple of 2 (it is: the
 * jump before it is).
 */
static void
m68k_emit_jump_table(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_block *block,
	size_t first,
	struct zc_buf *out)
{
	const struct cg_inst *jump;
	const struct cg_inst *entry;
	uint32_t func_symbol;
	uint32_t table_number;
	size_t entry_number;

	/* The table is numbered per function, and its labels per function symbol. */
	jump = cg_inst_at(block, (uint32_t)first);
	table_number = (uint32_t)jump->op[1].u.imm;
	func_symbol = m68k_function_symbol(func, module);

	/* Jumps to the table plus the entry the index register selects. */
	zc_buf_puts(out, "\tjmp\t");
	m68k_emit_memory(module, &jump->op[0].u.mem, out);
	zc_buf_putc(out, '\n');

	/* The table: 4-byte entries, each the distance from the table to a block. */
	zc_buf_puts(out, "\t.p2align\t2\n");
	cg_emit_local_label(module, func_symbol, 'j', table_number, out);
	zc_buf_puts(out, ":\n");
	for (entry_number = first + 1;
	     entry_number < cg_inst_count(block);
	     entry_number++) {
		entry = cg_inst_at(block, (uint32_t)entry_number);
		if (entry->opcode != M68K_JT_TARGET)
			break;

		zc_buf_puts(out, "\t.long\t");
		cg_emit_block_label(module, func_symbol, entry->op[0].u.block, out);
		zc_buf_puts(out, " - ");
		cg_emit_local_label(module, func_symbol, 'j', table_number, out);
		zc_buf_putc(out, '\n');
	}
}

/*
 * Writes the register list of movem: the data registers, then the address registers, each run of
 * two or more written as a range (%d2-%d4) and the runs separated by a slash.
 */
static void
m68k_emit_register_list(
	struct zc_buf *out,
	uint32_t mask)
{
	unsigned number;
	unsigned last;
	unsigned group_start;
	unsigned group;
	char letter;
	int written;

	/* A mask of nothing, or of registers beyond a7, is not a register list. */
	if (mask == 0 || mask > 0xffffU)
		zc_internal_error(__FILE__, __LINE__, "register list of nothing");

	/* Writes the runs of each group of eight registers in order. */
	written = 0;
	for (group = 0;
	     group < 2;
	     group++) {
		group_start = group * 8;
		letter = 'd';
		if (group == 1)
			letter = 'a';

		number = 0;
		while (number < 8) {
			if ((mask & ((uint32_t)1 << (group_start + number))) == 0) {
				number++;
				continue;
			}

			/* Finds the end of the run that starts here. */
			last = number;
			while (last + 1 < 8 && (mask & ((uint32_t)1 << (group_start + last + 1))) != 0)
				last++;

			/* A run of one register is its name, a longer run is the first and the last. */
			if (written)
				zc_buf_putc(out, '/');

			zc_buf_putc(out, '%');
			zc_buf_putc(out, letter);
			zc_buf_putc(out, (char)('0' + (int)number));
			if (last > number) {
				zc_buf_puts(out, "-%");
				zc_buf_putc(out, letter);
				zc_buf_putc(out, (char)('0' + (int)last));
			}

			written = 1;
			number = last + 1;
		}
	}
}

/* Writes a register with its '%' and its name at the access size. */
static void
m68k_emit_register(
	struct zc_buf *out,
	cg_reg reg,
	unsigned size)
{
	/* A virtual register that survived allocation is a fault of the allocator. */
	if (reg >= CG_VREG_BASE)
		zc_internal_error(__FILE__, __LINE__, "virtual register left after allocation");

	zc_buf_putc(out, '%');
	zc_buf_puts(out, m68k_register_name(reg, size));
}

/* Writes a signed decimal number, which also holds the most negative 64-bit value. */
static void
m68k_emit_number(
	struct zc_buf *out,
	int64_t value)
{
	char digits[24];
	uint64_t magnitude;
	unsigned count;

	/* The magnitude of a negative value is taken in unsigned arithmetic so that the most negative one does not overflow. */
	if (value < 0) {
		zc_buf_putc(out, '-');
		magnitude = (uint64_t)0 - (uint64_t)value;
	} else {
		magnitude = (uint64_t)value;
	}

	/* Collects the digits from the lowest up, and writes them back in the right order. */
	count = 0;
	do {
		digits[count] = (char)('0' + (int)(magnitude % 10));
		magnitude = magnitude / 10;
		count++;
	} while (magnitude != 0);

	while (count > 0) {
		count--;
		zc_buf_putc(out, digits[count]);
	}
}

/* Returns the suffix of an integer operand size. */
static const char *
m68k_size_suffix(
	unsigned size)
{
	/* The suffix letters are b, w and l for 1, 2 and 4 bytes. */
	switch (size) {
	case 1:
		return "b";
	case 2:
		return "w";
	case 4:
		return "l";
	default:
		zc_internal_error(__FILE__, __LINE__, "operand size has no suffix");
		return NULL;
	}
}

/*
 * Returns the data format suffix of the operand of a floating point instruction that is not a floating
 * point register: single or double for memory (long double is a double on this target), byte, word or long
 * for a data register and long for an immediate; a floating point register itself is extended.
 */
static const char *
m68k_float_suffix(
	const struct cg_operand *operand)
{
	int is_float;

	/* A memory operand of 4 bytes is a single, of 8 a double; 1 and 2 are integers. */
	if (operand->kind == CG_OPD_MEM) {
		switch (operand->size) {
		case 1:
			return "b";
		case 2:
			return "w";
		case 4:
			return "s";
		case 8:
			return "d";
		default:
			zc_internal_error(__FILE__, __LINE__, "floating point memory operand size has no suffix");
			return NULL;
		}
	}

	/* A register is a floating point register (extended) or holds an integer of its size. */
	if (operand->kind == CG_OPD_REG) {
		is_float = m68k_is_float_register(operand->u.reg);
		if (is_float)
			return "x";

		return m68k_size_suffix(operand->size);
	}

	/* An immediate is a long. */
	if (operand->kind == CG_OPD_IMM)
		return "l";

	/* Nothing else is the source of a floating point instruction. */
	zc_internal_error(__FILE__, __LINE__, "floating point operand without a format");
	return NULL;
}

/* Tells whether a register is an address register (a0..a7): 1 or 0. */
static int
m68k_is_address_register(
	cg_reg reg)
{
	/* The address registers are numbered together. */
	if (reg >= M68K_A0 && reg <= M68K_A7)
		return 1;

	/* Any other register is not one. */
	return 0;
}

/* Tells whether a register is a floating point register (fp0..fp7): 1 or 0. */
static int
m68k_is_float_register(
	cg_reg reg)
{
	/* The floating point registers are numbered together. */
	if (reg >= M68K_FP0 && reg <= M68K_FP7)
		return 1;

	/* Any other register is not one. */
	return 0;
}
