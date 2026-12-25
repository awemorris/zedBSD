/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The end of the i386 code generator: the frame of an allocated function
 * (slot offsets from ebp, the saves of the callee-saved registers, the
 * prologue and the epilogues), the spill loads and stores, and the AT&T text
 * of a function body.
 *
 * The frame, from the high addresses down:
 *
 *	ebp + 8 ...	the arguments the caller built
 *	ebp + 4		the return address
 *	ebp + 0		the caller's ebp
 *	ebp - 4 ...	the saves of ebx, esi and edi, in register order
 *	...		the slots (IR slots, floating-point slots, spill slots)
 *	esp + 0 ...	the arguments of the calls this function makes
 *
 * A caller keeps esp only a multiple of 4 at a call (the clang of the tree and
 * the program start-up do no better), so the frame relies on nothing more and
 * a slot that wants a stronger alignment is rounded up where it is used.  The
 * frame is sized 8 more than a multiple of 16 so that a function entered with
 * esp + 4 a multiple of 16 calls with esp a multiple of 16; that is only an
 * extra.  esi and edi are the spill scratch registers and are callee-saved, so
 * a function that has a spill slot saves both of them.
 *
 * Every instruction is one line of text: a tab, the mnemonic, a tab and the
 * operands separated by ", ", the source first and the destination last.  MIR
 * lists the destination first, so the operands are written in the reverse of
 * the MIR order; an operand the instruction takes implicitly (the divisor's
 * partners, the condition of a jump, the size of an x87 access) is left out.
 *
 * Values referenced: [SDM1] Vol.1 3.4.1.1 Table 3-2 (the names of the
 * general registers by operand size), [SDM1] Vol.1 appendix B "EFLAGS
 * Condition Codes" (the condition suffixes), [SDM2] Vol.2 (the pages of
 * the instructions named in i386_mnemonic: operand order and the size each
 * takes), [I386ABI] 1.0, 2.2.2 (the frame and its alignment).
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "i386/i386.h"

/* The most registers a prologue saves: ebx, esi and edi. */
#define I386_CALLEE_SAVED_MAX	3

/* The size of one saved register and of one word of the frame. */
#define I386_SAVE_SIZE		4U

/* The alignment of esp at a call, and the amount by which the frame is more than a multiple of it. */
#define I386_STACK_ALIGN	16U
#define I386_FRAME_BIAS		8U

/*
 * Names of the general registers by size: [hardware number 0..7][1, 2, 4
 * bytes -> 0..2], without the '%'.  A register without a byte form has no
 * name in the first column.
 *
 * Values referenced: [SDM1] Vol.1 3.4.1.1 Table 3-2.
 */
static const char *const i386_gpr_names[8][3] = {
	{ "al", "ax", "eax" },
	{ "cl", "cx", "ecx" },
	{ "dl", "dx", "edx" },
	{ "bl", "bx", "ebx" },
	{ NULL, "sp", "esp" },
	{ NULL, "bp", "ebp" },
	{ NULL, "si", "esi" },
	{ NULL, "di", "edi" }
};

/*
 * Condition suffixes by tttn, the number a condition has in the Jcc and SETcc opcodes.
 *
 * Values referenced: [SDM1] Vol.1 appendix B "EFLAGS Condition Codes" (the first name of each pair).
 */
static const char *const i386_condition_names[16] = {
	"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"
};

/*
 * How many operations the FARITH instruction names: the operations run from I386_FARITH_ADD to I386_FARITH_DIV.
 */
#define I386_EMIT_FARITH_COUNT	(I386_FARITH_DIV + 1)

/*
 * The x87 arithmetic by the operation number of the FARITH instruction, in the order of I386_FARITH_ADD,
 * I386_FARITH_SUB, I386_FARITH_MUL and I386_FARITH_DIV.  The instruction computes st(0) = st(0) op memory.
 */
static const char *const i386_farith_names[I386_EMIT_FARITH_COUNT] = {
	"fadd", "fsub", "fmul", "fdiv"
};

/*
 * The text of the last mnemonic i386_mnemonic built from a base and a suffix.
 *
 * The code generator is one thread, and a caller uses the text before it asks
 * for the next one, so one buffer is enough.  The longest is "lock cmpxchg8b".
 */
static char i386_mnemonic_text[24];

static unsigned i386_callee_saved_list(const struct cg_func *func, cg_reg *list);
static int i386_register_is_named(const struct cg_func *func, cg_reg reg);
static int i386_operand_names(const struct cg_operand *operand, cg_reg reg);
static int i386_function_has_spill_slot(const struct cg_func *func);
static int i386_function_has_opcode(const struct cg_func *func, uint32_t opcode);
static uint64_t i386_layout_slots(struct cg_func *func, uint64_t save_bytes);
static uint64_t i386_outgoing_area(const struct cg_func *func);
static uint64_t i386_frame_size(uint64_t needed, int keep_alignment);
static void i386_insert_prologue(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t frame_size);
static void i386_insert_epilogues(struct cg_func *func, const cg_reg *saved, unsigned saved_count);
static void i386_resolve_slots(struct cg_func *func, uint64_t outgoing);
static const char *i386_mnemonic(const struct cg_inst *inst);
static void i386_emit_inst(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);
static void i386_emit_operand(const struct cg_func *func, const struct ir_module *module, const struct cg_operand *operand, struct zc_buf *out);
static void i386_emit_memory(const struct ir_module *module, const struct cg_mem *mem, struct zc_buf *out);
static void i386_emit_symbol(const struct ir_module *module, uint32_t symbol, int64_t addend, enum cg_sym_ref ref, int from_table, struct zc_buf *out);
static void i386_emit_got_base(const struct cg_func *func, const struct ir_module *module, struct zc_buf *out);
static void i386_emit_atomic8(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, uint32_t number, struct zc_buf *out);
static void i386_emit_atomic8_loop(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, uint32_t number, struct zc_buf *out);
static void i386_emit_atomic8_cmpxchg(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, uint32_t number, struct zc_buf *out);
static void i386_emit_atomic8_label(const struct cg_func *func, const struct ir_module *module, uint32_t number, struct zc_buf *out);
static void i386_emit_atomic8_jump(const struct cg_func *func, const struct ir_module *module, const char *mnemonic, uint32_t number, struct zc_buf *out);
static void i386_emit_atomic8_text(struct zc_buf *out, const char *text);
static void i386_emit_atomic8_from_slot(const struct cg_func *func, const struct ir_module *module, const char *mnemonic, const struct cg_operand *slot, int64_t extra, const char *reg, struct zc_buf *out);
static void i386_emit_atomic8_to_slot(const struct cg_func *func, const struct ir_module *module, const char *mnemonic, const char *reg, const struct cg_operand *slot, int64_t extra, struct zc_buf *out);
static void i386_emit_jump_table(const struct cg_func *func, const struct ir_module *module, const struct cg_block *block, size_t first, struct zc_buf *out);
static void i386_emit_reversed(const struct cg_func *func, const struct ir_module *module, const struct cg_inst *inst, struct zc_buf *out);
static void i386_emit_stack_adjust(const struct cg_inst *inst, struct zc_buf *out);
static const char *i386_size_suffix(unsigned size);
static const char *i386_x87_suffix(unsigned size);
static const char *i386_x87_integer_suffix(unsigned size);
static const char *i386_join_mnemonic(const char *base, const char *suffix_first, const char *suffix_second);
static void i386_emit_number(struct zc_buf *out, int64_t value);
static void i386_emit_register(struct zc_buf *out, cg_reg reg, unsigned size);

/*
 * Appends the load or store of a physical register from or to a spill slot.
 *
 * A register moves as one word.  The move does not change the flags a
 * compare in front of a branch, or the carry an add-with-carry reads, has set.
 */
void
i386_spill_code(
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

	/* The instruction goes at the end; the allocator puts the list where it belongs. */
	inst = zc_vec_push(insts);
	memset(inst, 0, sizeof(*inst));
	inst->opcode = I386_MOV;
	inst->operand_count = 2;

	/* A load reads the slot into the register and a store writes the register into the slot. */
	if (is_load) {
		inst->op[0] = cg_opd_reg(reg, 4);
		inst->op[1] = cg_opd_slot((uint32_t)slot, 0, 4);
	} else {
		inst->op[0] = cg_opd_slot((uint32_t)slot, 0, 4);
		inst->op[1] = cg_opd_reg(reg, 4);
	}
}

/*
 * Lays out the frame of an allocated function: slots, saves, prologue and epilogues.
 *
 * ebp is the frame pointer of every function.  Below the saved ebp come the
 * saves of the preserved registers the function uses, then the slots, then the
 * arguments of the calls at esp.  The whole is 8 more than a multiple of 16,
 * which keeps esp a multiple of 16 where the function calls when it was entered
 * that way and costs nothing when it was not; a function with no call, no stack
 * allocation and nothing in its frame needs no frame at all.
 */
void
i386_finish_frame(
	struct cg_func *func)
{
	cg_reg saved[I386_CALLEE_SAVED_MAX];
	unsigned saved_count;
	uint64_t save_bytes;
	uint64_t slots_depth;
	uint64_t outgoing;
	uint64_t frame_size;
	int keep_alignment;

	/* Finds the preserved registers the function uses, which the prologue has to save. */
	saved_count = i386_callee_saved_list(func, saved);
	save_bytes = (uint64_t)saved_count * I386_SAVE_SIZE;

	/* Places the slots below the saves and measures the arguments of the calls. */
	slots_depth = i386_layout_slots(func, save_bytes);
	outgoing = i386_outgoing_area(func);

	/* A call and a stack allocation keep esp a multiple of 16 where they happen, when it was entered that way. */
	keep_alignment = 0;
	if (i386_function_has_opcode(func, I386_CALL))
		keep_alignment = 1;

	if (i386_function_has_opcode(func, I386_ALLOCA_ADDR))
		keep_alignment = 1;

	/* After the return address and the pushed ebp, the rest of the frame has to keep esp aligned. */
	frame_size = i386_frame_size(slots_depth + outgoing, keep_alignment);
	if (frame_size > 0x7fffffffUL)
		zc_internal_error(__FILE__, __LINE__, "frame larger than 2 GiB");

	/* Opens the entry block and closes every return. */
	i386_insert_prologue(func, saved, saved_count, frame_size);
	i386_insert_epilogues(func, saved, saved_count);

	/* Turns the slot operands into ebp offsets and points stack allocations above the arguments. */
	i386_resolve_slots(func, outgoing);

	/* The stack goes down by the pushed ebp and by the rest of the frame. */
	func->frame_size = frame_size + 4;
}

/*
 * Writes one function's body as AT&T assembly: block labels, instructions and jump tables.
 *
 * Every block gets a label, the entry block too.  A table jump is followed in
 * its block by the entries of its table, which are written with it as data.
 */
void
i386_emit_body(
	const struct cg_func *func,
	const struct ir_module *module,
	struct zc_buf *out)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t func_symbol;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t atomic_number;

	/* The expansions of 8-byte atomic accesses name their labels by their order in the function. */
	atomic_number = 0;

	/* The labels are numbered by the symbol of the function. */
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

			/* A table jump writes its table, which takes the table entries that follow it. */
			if (inst->opcode == I386_JMP_TABLE) {
				i386_emit_jump_table(func, module, block, inst_number, out);
				while (inst_number + 1 < cg_inst_count(block) && cg_inst_at(block, inst_number + 1)->opcode == I386_JT_TARGET)
					inst_number++;

				continue;
			}

			/* An 8-byte atomic access is several lines of text, with a label of its own. */
			if (inst->opcode == I386_ATOMIC8) {
				i386_emit_atomic8(func, module, inst, atomic_number, out);
				atomic_number++;
				continue;
			}

			i386_emit_inst(func, module, inst, out);
		}
	}
}

/*
 * Returns the AT&T name of a register accessed with size bytes, without '%'.
 *
 * Only the first four registers have a byte form; a virtual register, esp
 * read as a byte, or a size other than 1, 2 and 4 has no name.
 */
const char *
i386_register_name(
	cg_reg reg,
	unsigned size)
{
	const char *name;
	unsigned size_index;

	/* Only the eight general registers are named; a virtual register has no name here. */
	if (reg < I386_EAX || reg > I386_EDI)
		zc_internal_error(__FILE__, __LINE__, "register without a name");

	/* The columns of the table are the sizes 1, 2 and 4. */
	switch (size) {
	case 1:
		size_index = 0;
		break;
	case 2:
		size_index = 1;
		break;
	case 4:
		size_index = 2;
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "general register accessed with an unknown size");
		size_index = 0;
		break;
	}

	/* A register with no byte form cannot be accessed as a byte. */
	name = i386_gpr_names[reg - I386_EAX][size_index];
	if (name == NULL)
		zc_internal_error(__FILE__, __LINE__, "register without a byte form accessed as a byte");

	/* Succeeded: the name of that part of the register. */
	return name;
}

/*
 * Lists the callee-saved registers the function uses, in register order.
 *
 * A register is used when the allocation gave it to a virtual register, when
 * an instruction names it (a fixed register the lowering wrote), or, for esi
 * and edi, when the function has a spill slot: they are the spill scratch
 * registers.
 */
static unsigned
i386_callee_saved_list(
	const struct cg_func *func,
	cg_reg *list)
{
	uint64_t callee_saved;
	uint64_t bit;
	unsigned count;
	int has_spill;
	int used;
	cg_reg reg;

	/* The registers a call preserves are the ones the general class names, so the list and the allocator agree. */
	callee_saved = i386_cg_target_ops.classes[I386_CLASS_GPR].callee_saved;
	has_spill = i386_function_has_spill_slot(func);

	/* Takes each preserved register that is used, from the lowest number up. */
	count = 0;
	for (reg = I386_EAX;
	     reg <= I386_EDI;
	     reg++) {
		bit = (uint64_t)1 << reg;
		if ((callee_saved & bit) == 0)
			continue;

		/* The allocation records the registers it gave out. */
		used = 0;
		if ((func->used_callee_saved & bit) != 0)
			used = 1;

		/* The scratch registers are used by every spill. */
		if (has_spill && (reg == I386_ESI || reg == I386_EDI))
			used = 1;

		/* A register the lowering fixed is named by an instruction. */
		if (!used)
			used = i386_register_is_named(func, reg);

		if (!used)
			continue;

		list[count] = reg;
		count++;
	}

	/* Succeeded: how many registers the prologue saves. */
	return count;
}

/* Tells whether an instruction of the function names the register, as an operand or in a memory operand: 1 or 0. */
static int
i386_register_is_named(
	const struct cg_func *func,
	cg_reg reg)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;

	/* Looks at every operand of every instruction. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);

			/* The expansion of an 8-byte atomic access uses ebx and esi without naming them. */
			if (inst->opcode == I386_ATOMIC8 && (reg == I386_EBX || reg == I386_ESI))
				return 1;

			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				if (i386_operand_names(&inst->op[position], reg))
					return 1;
			}
		}
	}

	/* No instruction names it. */
	return 0;
}

/* Tells whether an operand is the register or a memory operand with it as base or index: 1 or 0. */
static int
i386_operand_names(
	const struct cg_operand *operand,
	cg_reg reg)
{
	/* A register operand is the register or not. */
	if (operand->kind == CG_OPD_REG)
		return operand->u.reg == reg;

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
i386_function_has_spill_slot(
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

/* Tells whether any instruction of the function has the opcode: 1 or 0. */
static int
i386_function_has_opcode(
	const struct cg_func *func,
	uint32_t opcode)
{
	const struct cg_block *block;
	uint32_t block_number;
	uint32_t inst_number;

	/* Looks at every instruction. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			if (cg_inst_at(block, inst_number)->opcode == opcode)
				return 1;
		}
	}

	/* None has it. */
	return 0;
}

/*
 * Assigns slot offsets from ebp below the callee-saved saves and returns how far the lowest slot byte is below ebp.
 *
 * The slots are placed as cg_frame_assign orders them, from the lowest address up, and the whole area is lowered
 * until its start is a multiple of 4.  ebp is only a multiple of 4, so a slot that needs more has been made larger by
 * the selection, which rounds its address up where it is used.
 */
static uint64_t
i386_layout_slots(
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
	if (max_align > I386_SAVE_SIZE)
		zc_internal_error(__FILE__, __LINE__, "frame slot aligned to more than 4 bytes was not rounded by the selection");

	/* The area ends where the saves begin, so its start is that far below ebp, rounded to a word. */
	depth = cg_align_up(save_bytes + area_end, I386_SAVE_SIZE);

	/* Turns each offset from the start of the area into an offset from ebp. */
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		slot = cg_slot_at(func, slot_number);

		/* A slot of size zero has no place in the frame. */
		if (slot->size == 0)
			continue;

		slot->offset = slot->offset - (int64_t)depth;
	}

	/* Succeeded: the distance from ebp to the lowest slot byte. */
	return depth;
}

/* Returns the size of the outgoing argument area of the function's calls. */
static uint64_t
i386_outgoing_area(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint64_t largest;
	uint64_t stack_bytes;
	uint32_t block_number;
	uint32_t inst_number;

	/* Looks at every call, since each one builds its arguments at esp. */
	largest = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode != I386_CALL)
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

/*
 * Returns the size to subtract from esp for a frame that needs the bytes.
 *
 * With alignment to keep, the size is the least one at or above the need that is 8 more than a multiple of 16
 * (with ebp, the return address and the pushed ebp above it, esp is then a multiple of 16 when the function was
 * entered with esp + 4 a multiple of 16).  Without, a frame of nothing is nothing, and any other need is rounded
 * the same way.  Nothing depends on the rounding for correctness.
 */
static uint64_t
i386_frame_size(
	uint64_t needed,
	int keep_alignment)
{
	/* A function that calls nothing and keeps nothing in its frame has no frame to size. */
	if (needed == 0 && !keep_alignment)
		return 0;

	/* The smallest size is the bias itself. */
	if (needed <= I386_FRAME_BIAS)
		return I386_FRAME_BIAS;

	/* Succeeded: the need rounded up to 8 above a multiple of 16. */
	return cg_align_up(needed - I386_FRAME_BIAS, I386_STACK_ALIGN) + I386_FRAME_BIAS;
}

/* Inserts the prologue: push ebp, set ebp, reserve the frame, save registers. */
static void
i386_insert_prologue(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count,
	uint64_t frame_size)
{
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t position;
	unsigned saved_number;

	/* The entry block opens with the frame pointer chain. */
	block = cg_block_at(func, 0);
	position = 0;

	inst = cg_insert(block, position, I386_PUSH, 1, NULL);
	inst->op[0] = cg_opd_reg(I386_EBP, 4);
	position++;

	inst = cg_insert(block, position, I386_MOV, 2, NULL);
	inst->op[0] = cg_opd_reg(I386_EBP, 4);
	inst->op[1] = cg_opd_reg(I386_ESP, 4);
	position++;

	/* Reserves the saves, the slots and the outgoing arguments below ebp; a frame of nothing needs no subtraction. */
	if (frame_size != 0) {
		inst = cg_insert(block, position, I386_SUB, 2, NULL);
		inst->op[0] = cg_opd_reg(I386_ESP, 4);
		inst->op[1] = cg_opd_imm((int64_t)frame_size, 4);
		position++;
	}

	/* Saves each preserved register the function uses just below the saved ebp, four bytes each. */
	for (saved_number = 0;
	     saved_number < saved_count;
	     saved_number++) {
		inst = cg_insert(block, position, I386_MOV, 2, NULL);
		inst->op[0] = cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -(int64_t)I386_SAVE_SIZE * (int64_t)(saved_number + 1), 4);
		inst->op[1] = cg_opd_reg(saved[saved_number], 4);
		position++;
	}
}

/* Inserts an epilogue before every return, with or without the pop of the hidden pointer. */
static void
i386_insert_epilogues(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count)
{
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t position;
	unsigned saved_number;

	/* Visits every block, since any of them may return. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode != I386_RET && inst->opcode != I386_RET_POP)
				continue;

			/* Restores the preserved registers from their saves. */
			position = inst_number;
			for (saved_number = 0;
			     saved_number < saved_count;
			     saved_number++) {
				inst = cg_insert(block, position, I386_MOV, 2, NULL);
				inst->op[0] = cg_opd_reg(saved[saved_number], 4);
				inst->op[1] = cg_opd_mem(I386_EBP, CG_REG_NONE, 1, -(int64_t)I386_SAVE_SIZE * (int64_t)(saved_number + 1), 4);
				position++;
			}

			/* Drops the frame: esp returns to the saved ebp, which is then restored. */
			inst = cg_insert(block, position, I386_MOV, 2, NULL);
			inst->op[0] = cg_opd_reg(I386_ESP, 4);
			inst->op[1] = cg_opd_reg(I386_EBP, 4);
			position++;

			inst = cg_insert(block, position, I386_POP, 1, NULL);
			inst->op[0] = cg_opd_reg(I386_EBP, 4);
			position++;

			/* The return itself is now at position; the loop moves on past it. */
			inst_number = position;
		}
	}
}

/* Rewrites slot operands to ebp-relative addresses and fixes alloca addresses. */
static void
i386_resolve_slots(
	struct cg_func *func,
	uint64_t outgoing)
{
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;

	/* Every slot is reached from ebp, whose distance to the slots does not change when esp moves. */
	cg_frame_resolve_slots(func, I386_EBP, 0);

	/* Visits every instruction for the stack allocations. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode != I386_ALLOCA_ADDR)
				continue;

			/* The allocated block starts at esp above the outgoing arguments, which are built at esp itself. */
			inst->opcode = I386_LEA;
			inst->operand_count = 2;
			inst->op[1] = cg_opd_mem(I386_ESP, CG_REG_NONE, 1, (int64_t)outgoing, 4);
		}
	}
}

/*
 * Returns the AT&T mnemonic of an instruction with its size suffix.
 *
 * The size comes from the operand that carries the width of the access.  An
 * instruction that is not one line of assembly (the table jump with its
 * entries, a stack allocation that frame layout has not resolved, the
 * adjustment of esp) has no mnemonic and gets NULL.  The text is valid until
 * the next call.
 */
static const char *
i386_mnemonic(
	const struct cg_inst *inst)
{
	const char *base;
	const char *first;
	const char *second;
	const char *text;
	unsigned condition;

	/*
	 * Picks the name by the opcode.  A fixed name is returned as it is; a
	 * sized one is a base with the suffixes the operands call for.
	 */
	first = NULL;
	second = NULL;
	switch (inst->opcode) {
	case I386_MOV:
		base = "mov";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_MOVSX:
		base = "movs";
		first = i386_size_suffix(inst->op[1].size);
		second = i386_size_suffix(inst->op[0].size);
		break;
	case I386_MOVZX:
		base = "movz";
		first = i386_size_suffix(inst->op[1].size);
		second = i386_size_suffix(inst->op[0].size);
		break;
	case I386_LEA:
		base = "lea";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_ADD:
		base = "add";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_ADC:
		base = "adc";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_SUB:
		base = "sub";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_SBB:
		base = "sbb";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_AND:
		base = "and";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_OR:
		base = "or";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_XOR:
		base = "xor";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_CMP:
		base = "cmp";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_TEST:
		base = "test";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_IMUL2:
	case I386_IMUL3:
		base = "imul";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_MUL1:
		base = "mul";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_NEG:
		base = "neg";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_NOT:
		base = "not";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_SHL:
		base = "shl";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_SHR:
		base = "shr";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_SAR:
		base = "sar";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_SHLD:
		base = "shld";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_SHRD:
		base = "shrd";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_CLTD:
		return "cltd";
	case I386_IDIV:
		base = "idiv";
		first = i386_size_suffix(inst->op[2].size);
		break;
	case I386_DIV:
		base = "div";
		first = i386_size_suffix(inst->op[2].size);
		break;
	case I386_SETCC:
		condition = (unsigned)inst->op[1].u.imm & 15U;
		base = "set";
		first = i386_condition_names[condition];
		break;
	case I386_JCC:
		condition = (unsigned)inst->op[0].u.imm & 15U;
		base = "j";
		first = i386_condition_names[condition];
		break;
	case I386_JMP:
		return "jmp";
	case I386_CALL:
		return "call";
	case I386_RET:
	case I386_RET_POP:
		return "ret";
	case I386_PUSH:
		return "pushl";
	case I386_POP:
		return "popl";
	case I386_FLD:
		base = "fld";
		first = i386_x87_suffix(inst->op[0].size);
		break;
	case I386_FSTP:
		base = "fstp";
		first = i386_x87_suffix(inst->op[0].size);
		break;
	case I386_FILD:
		base = "fild";
		first = i386_x87_integer_suffix(inst->op[0].size);
		break;
	case I386_FISTP:
		base = "fistp";
		first = i386_x87_integer_suffix(inst->op[0].size);
		break;
	case I386_FARITH:
		/* The operation is the immediate: add, subtract, multiply or divide, with the size of the memory operand. */
		if (inst->op[0].u.imm < 0 || inst->op[0].u.imm >= I386_EMIT_FARITH_COUNT)
			zc_internal_error(__FILE__, __LINE__, "unknown x87 operation");

		base = i386_farith_names[inst->op[0].u.imm];
		first = i386_x87_suffix(inst->op[1].size);
		break;
	case I386_FCHS:
		return "fchs";
	case I386_FUCOMPP:
		return "fucompp";
	case I386_FNSTSW_AX:
		return "fnstsw";
	case I386_SAHF:
		return "sahf";
	case I386_UD2:
		return "ud2";
	case I386_FUCOMIP:
		return "fucomip";
	case I386_FPOP:
		return "fstp";
	case I386_FNSTCW:
		return "fnstcw";
	case I386_FLDCW:
		return "fldcw";
	case I386_XCHG:
		base = "xchg";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_LOCK_XADD:
		base = "lock xadd";
		first = i386_size_suffix(inst->op[0].size);
		break;
	case I386_LOCK_CMPXCHG:
		base = "lock cmpxchg";
		first = i386_size_suffix(inst->op[1].size);
		break;
	case I386_LOCK_CMPXCHG8B:
		return "lock cmpxchg8b";
	case I386_SP_ADJUST:
	case I386_JMP_TABLE:
	case I386_JT_TARGET:
	case I386_ALLOCA_ADDR:
	case I386_GOT_BASE:
		return NULL;
	case I386_LOCK_ARITH:
		/* The operation is the third operand: AND, OR or XOR, with the size of the memory operand. */
		first = i386_size_suffix(inst->op[0].size);
		if (inst->op[2].u.imm == I386_AND)
			base = "lock and";
		else if (inst->op[2].u.imm == I386_OR)
			base = "lock or";
		else if (inst->op[2].u.imm == I386_XOR)
			base = "lock xor";
		else {
			zc_internal_error(__FILE__, __LINE__, "unknown locked operation");
			return NULL;
		}

		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "opcode without a mnemonic");
		return NULL;
	}

	/* Joins the base with its suffixes in the shared text. */
	text = i386_join_mnemonic(base, first, second);

	/* Succeeded: the mnemonic, valid until the next call. */
	return text;
}

/*
 * Writes an inline assembly statement: nothing for an empty text; else a
 * tab, the text (expanded unless basic: %% is one %, and an optional
 * modifier k, w, b or c and an operand number write that operand) and a
 * newline unless the text already ends with one.  The lowering has refused
 * a byte of a register that has no byte form.
 *
 * Values referenced: GCC 14 manual, gcc.gnu.org/onlinedocs/gcc-14.2.0/gcc/
 * Extended-Asm.html (the public user documentation, not code: %% and %N
 * in the template, and "x86 Operand Modifiers") (k: the 32-bit name,
 * w: the 16-bit name, b: the low 8-bit name, c: a constant without '$').
 */
void
i386_emit_asm(
	const struct cg_asm *inline_asm,
	struct zc_buf *out)
{
	const char *text;
	const struct cg_asm_operand *operand;
	size_t length;
	size_t position;
	unsigned long number;
	unsigned size;
	char modifier;
	char last;

	text = inline_asm->text;
	length = strlen(text);

	/* An empty text writes nothing at all. */
	if (length == 0)
		return;

	/* The text starts on its own line, indented like an instruction. */
	zc_buf_putc(out, '\t');
	last = '\0';

	/* A basic statement is written as it is. */
	if (inline_asm->is_basic) {
		zc_buf_puts(out, text);
		last = text[length - 1];
	}

	/* An extended statement has its operands filled in. */
	position = 0;
	while (!inline_asm->is_basic && position < length) {
		/* Any character but '%' is copied. */
		if (text[position] != '%') {
			zc_buf_putc(out, text[position]);
			last = text[position];
			position++;
			continue;
		}

		/* "%%" is one '%'. */
		position++;
		if (text[position] == '%') {
			zc_buf_putc(out, '%');
			last = '%';
			position++;
			continue;
		}

		/* Otherwise an optional modifier letter and an operand number follow. */
		modifier = '\0';
		if (text[position] == 'k' || text[position] == 'w' || text[position] == 'b' || text[position] == 'h' || text[position] == 'c') {
			modifier = text[position];
			position++;
		}

		if (text[position] < '0' || text[position] > '9')
			zc_internal_error(__FILE__, __LINE__, "asm text with a '%' that names no operand");

		number = 0;
		while (text[position] >= '0' && text[position] <= '9') {
			number = number * 10 + (unsigned long)(text[position] - '0');
			position++;
			if (number >= inline_asm->operand_count)
				zc_internal_error(__FILE__, __LINE__, "asm text names an operand that does not exist");
		}

		operand = &inline_asm->operands[number];
		last = 'x';

		/* A register is written at the size the modifier names, or at its own size. */
		if (operand->kind == CG_ASM_REG) {
			/* The high byte of ax, cx, dx or bx: the 16-bit name's first letter and "h". */
			if (modifier == 'h') {
				zc_buf_putc(out, '%');
				zc_buf_putc(out, i386_register_name(operand->reg, 2)[0]);
				zc_buf_putc(out, 'h');
				continue;
			}

			size = operand->size;
			if (modifier == 'k')
				size = 4;
			else if (modifier == 'w')
				size = 2;
			else if (modifier == 'b')
				size = 1;

			i386_emit_register(out, operand->reg, size);
			continue;
		}

		/* A memory operand is the memory its address register holds. */
		if (operand->kind == CG_ASM_MEM) {
			zc_buf_putc(out, '(');
			i386_emit_register(out, operand->reg, 4);
			zc_buf_putc(out, ')');
			continue;
		}

		/* A constant is written with '$' unless the modifier c asks for the bare number. */
		if (modifier != 'c')
			zc_buf_putc(out, '$');

		i386_emit_number(out, operand->imm);
	}

	/* The statement ends its line. */
	if (last != '\n')
		zc_buf_putc(out, '\n');
}

/* Writes one instruction line. */
static void
i386_emit_inst(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	const char *mnemonic;

	/* The jump table and its entries are written together by the body. */
	if (inst->opcode == I386_JT_TARGET || inst->opcode == I386_JMP_TABLE)
		zc_internal_error(__FILE__, __LINE__, "table jump written as a plain instruction");

	/* A stack allocation has to be turned into an address by the frame layout first. */
	if (inst->opcode == I386_ALLOCA_ADDR)
		zc_internal_error(__FILE__, __LINE__, "stack allocation address left after frame layout");

	/* The table's pointer takes several lines. */
	if (inst->opcode == I386_GOT_BASE) {
		i386_emit_got_base(func, module, out);
		return;
	}

	/* The adjustment of esp is an add or a subtract by the sign of its amount. */
	if (inst->opcode == I386_SP_ADJUST) {
		i386_emit_stack_adjust(inst, out);
		return;
	}

	/* An inline assembly statement is the text its author wrote, with the operands filled in. */
	if (inst->opcode == I386_ASM) {
		i386_emit_asm(inst->inline_asm, out);
		return;
	}

	/* Every other instruction is one line that starts with its mnemonic. */
	mnemonic = i386_mnemonic(inst);
	zc_buf_putc(out, '\t');
	zc_buf_puts(out, mnemonic);

	/* Picks which operands are written and in what order. */
	switch (inst->opcode) {
	case I386_RET:
	case I386_CLTD:
	case I386_FCHS:
	case I386_FUCOMPP:
	case I386_SAHF:
	case I386_UD2:
		/* These take every operand implicitly. */
		break;

	case I386_RET_POP:
		/* The hidden pointer the callee pops is the immediate. */
		zc_buf_putc(out, '\t');
		i386_emit_operand(func, module, &inst->op[0], out);
		break;

	case I386_FNSTSW_AX:
		/* The status word goes to ax. */
		zc_buf_puts(out, "\t%ax");
		break;

	case I386_SETCC:
		/* The register is the first operand; the condition is in the mnemonic. */
		zc_buf_putc(out, '\t');
		i386_emit_operand(func, module, &inst->op[0], out);
		break;

	case I386_NEG:
	case I386_NOT:
	case I386_PUSH:
	case I386_POP:
	case I386_JMP:
	case I386_MUL1:
	case I386_FLD:
	case I386_FSTP:
	case I386_FILD:
	case I386_FISTP:
	case I386_FNSTCW:
	case I386_FLDCW:
	case I386_LOCK_CMPXCHG8B:
		/* One operand: the first. */
		zc_buf_putc(out, '\t');
		i386_emit_operand(func, module, &inst->op[0], out);
		break;

	case I386_JCC:
		/* The condition is in the mnemonic, the target is the second operand. */
		zc_buf_putc(out, '\t');
		i386_emit_operand(func, module, &inst->op[1], out);
		break;

	case I386_IDIV:
	case I386_DIV:
		/* eax and edx are implicit; the divisor is the third operand. */
		zc_buf_putc(out, '\t');
		i386_emit_operand(func, module, &inst->op[2], out);
		break;

	case I386_CALL:
		/* A direct call names the symbol as a target, not as a value; an indirect one has a star before the register or memory it goes through. */
		zc_buf_putc(out, '\t');
		if (inst->op[0].kind == CG_OPD_SYM) {
			i386_emit_symbol(module, inst->op[0].u.sym.symbol, inst->op[0].u.sym.addend, inst->op[0].u.sym.ref, 0, out);
			break;
		}

		/* The call that finds a thread-local block names a function no symbol of the module stands for: a memory operand of no symbol and the general-dynamic kind. */
		if (inst->op[0].kind == CG_OPD_MEM && inst->op[0].u.mem.symbol == 0 && inst->op[0].u.mem.ref == CG_REF_TLS_GD) {
			zc_buf_puts(out, "___tls_get_addr@PLT");
			break;
		}

		if (inst->op[0].kind == CG_OPD_REG || inst->op[0].kind == CG_OPD_MEM)
			zc_buf_putc(out, '*');

		i386_emit_operand(func, module, &inst->op[0], out);
		break;

	case I386_FARITH:
		/* st(0) = st(0) op memory: the memory is the second operand. */
		zc_buf_putc(out, '\t');
		i386_emit_operand(func, module, &inst->op[1], out);
		break;

	case I386_FUCOMIP:
		/* Compares st(0) with st(1) and pops st(0). */
		zc_buf_puts(out, "\t%st(1), %st");
		break;

	case I386_FPOP:
		/* Stores st(0) into itself, which pops it and keeps nothing. */
		zc_buf_puts(out, "\t%st(0)");
		break;

	case I386_XCHG:
	case I386_LOCK_XADD:
		/* The register is the source and the memory the destination, as MIR already has them. */
		zc_buf_putc(out, '\t');
		i386_emit_operand(func, module, &inst->op[0], out);
		zc_buf_puts(out, ", ");
		i386_emit_operand(func, module, &inst->op[1], out);
		break;

	case I386_LOCK_CMPXCHG:
		/* The expected value in eax is implicit: the new value is the source, the memory the destination. */
		zc_buf_putc(out, '\t');
		i386_emit_operand(func, module, &inst->op[1], out);
		zc_buf_puts(out, ", ");
		i386_emit_operand(func, module, &inst->op[2], out);
		break;

	case I386_LOCK_ARITH:
		/* The value is the source and the memory the destination; the operation is in the mnemonic. */
		zc_buf_putc(out, '\t');
		i386_emit_operand(func, module, &inst->op[1], out);
		zc_buf_puts(out, ", ");
		i386_emit_operand(func, module, &inst->op[0], out);
		break;

	default:
		/* The rest list their operands in the reverse of MIR order. */
		i386_emit_reversed(func, module, inst, out);
		break;
	}

	/* Ends the line. */
	zc_buf_putc(out, '\n');
}

/*
 * Writes the lines that put the start of the global offset table in ebx: the address after the call is read back from the stack, and
 * the distance from there to the table is added.
 *
 * The usual spelling of the addition is $_GLOBAL_OFFSET_TABLE_+[.-label], where [.-label] is the distance from the label (the pop) to
 * the add instruction: 1, the size of the pop.  The assembler here has no expression with a difference of "." and a label, so the 1 is
 * written out.  The relocation it makes is R_386_GOTPC, whose value is the table's address plus the addend minus the place of the
 * field, and the assembler adds to the 1 the distance of the field from the start of the instruction (2: the opcode and the ModRM
 * byte), so the addend is 3, the number the usual spelling gives.  The field's place is label + 1 + 2, so the field holds
 * table - label, and ebx, which the pop made the address of the label, becomes the table's start.
 */
static void
i386_emit_got_base(
	const struct cg_func *func,
	const struct ir_module *module,
	struct zc_buf *out)
{
	uint32_t func_symbol;

	/* The label after the call is numbered by the function's symbol. */
	func_symbol = ir_symbol_find(module, func->name);
	if (func_symbol == IR_NONE)
		zc_internal_error(__FILE__, __LINE__, "function without a symbol");

	/* The call to the next instruction pushes its own address, which the pop takes. */
	zc_buf_puts(out, "\tcall\t");
	cg_emit_local_label(module, func_symbol, 'g', 0, out);
	zc_buf_putc(out, '\n');
	cg_emit_local_label(module, func_symbol, 'g', 0, out);
	zc_buf_puts(out, ":\n\tpopl\t%ebx\n\taddl\t$_GLOBAL_OFFSET_TABLE_+1, %ebx\n");
}

/*
 * Writes the text of an I386_ATOMIC8: the lines the 8-byte access expands to.
 *
 * The slots of the operands are ebp offsets by now.  esi holds the object's address; a locked CMPXCHG8B on it takes edx:eax and
 * ecx:ebx.  Position-independent code keeps its table pointer in ebx, so the expansion saves it on the stack, which the slots
 * (from ebp) do not feel, and restores it at the end.
 *
 * With an x87 a load and a store that is not ordered with later loads are one 64-bit integer access of the x87, which does one
 * access when the object is 8-byte aligned and which does not write the memory a load reads.  Without an x87 a load is a locked
 * compare-and-exchange of a value with itself, which writes the memory, and a store is the loop of an exchange.
 *
 * Procedure referenced: [SDM2] Vol.2 CMPXCHG8B, FILD and FISTP pages; [SDM3] Vol.3A 8.1.1 "Guaranteed Atomic Operations".
 */
static void
i386_emit_atomic8(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	uint32_t number,
	struct zc_buf *out)
{
	const struct cg_operand *addresses;
	const struct cg_operand *third;
	int soft_float;
	int64_t kind;

	kind = inst->op[0].u.imm;
	addresses = &inst->op[1];
	third = &inst->op[2];
	soft_float = (module->features & ZC_FEAT_SOFT_FLOAT) != 0;

	/* The table pointer of position-independent code is in ebx, which the expansion uses. */
	if (module->pic)
		i386_emit_atomic8_text(out, "pushl\t%ebx");

	/* The object's address is in esi in every kind. */
	i386_emit_atomic8_from_slot(func, module, "movl", addresses, 0, "%esi", out);

	/* Picks the sequence by the kind and by whether the x87 is there. */
	if (kind == 0 && !soft_float) {
		/* The x87 loads the 64-bit integer without changing the memory and stores it into the result slot, which is the third operand of a load. */
		i386_emit_atomic8_text(out, "fildll\t(%esi)");
		zc_buf_puts(out, "\tfistpll\t");
		i386_emit_operand(func, module, third, out);
		zc_buf_putc(out, '\n');
	} else if (kind == 0) {
		/* A compare-and-exchange of a value with itself reads it: ecx:ebx are copies of edx:eax, whatever those hold. */
		i386_emit_atomic8_text(out, "xorl\t%eax, %eax");
		i386_emit_atomic8_text(out, "xorl\t%edx, %edx");
		i386_emit_atomic8_text(out, "movl\t%eax, %ebx");
		i386_emit_atomic8_text(out, "movl\t%edx, %ecx");
		i386_emit_atomic8_text(out, "lock cmpxchg8b\t(%esi)");
		i386_emit_atomic8_to_slot(func, module, "movl", "%eax", third, 0, out);
		i386_emit_atomic8_to_slot(func, module, "movl", "%edx", third, 4, out);
	} else if (kind == 1 && !soft_float) {
		/* The x87 stores the 64-bit integer in one access; the third operand of a store is its value. */
		zc_buf_puts(out, "\tfildll\t");
		i386_emit_operand(func, module, third, out);
		zc_buf_putc(out, '\n');
		i386_emit_atomic8_text(out, "fistpll\t(%esi)");
	} else if (kind == 8) {
		i386_emit_atomic8_cmpxchg(func, module, inst, number, out);
	} else {
		i386_emit_atomic8_loop(func, module, inst, number, out);
	}

	/* The table pointer comes back. */
	if (module->pic)
		i386_emit_atomic8_text(out, "popl\t%ebx");
}

/*
 * Writes the loop of a read-modify-write, an exchange or a store: read the old value into edx:eax, make the new one in ecx:ebx,
 * and try a locked compare-and-exchange until memory still held the old value.  The old value is left in edx:eax and goes to the
 * result when there is one.
 */
static void
i386_emit_atomic8_loop(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	uint32_t number,
	struct zc_buf *out)
{
	const struct cg_operand *value;
	const char *low_operation;
	const char *high_operation;
	int64_t kind;

	kind = inst->op[0].u.imm;
	value = &inst->op[2];

	/* The first look at memory is two reads; the compare-and-exchange finds out whether they were one value. */
	i386_emit_atomic8_text(out, "movl\t(%esi), %eax");
	i386_emit_atomic8_text(out, "movl\t4(%esi), %edx");
	i386_emit_atomic8_label(func, module, number, out);

	/* The new value starts as the old one, and is replaced or combined with the operand. */
	i386_emit_atomic8_text(out, "movl\t%eax, %ebx");
	i386_emit_atomic8_text(out, "movl\t%edx, %ecx");

	/* An exchange and a store take the operand; an add and a subtract carry from the low word to the high; the bit operations work on each word. */
	switch (kind) {
	case 3:
		low_operation = "addl";
		high_operation = "adcl";
		break;

	case 4:
		low_operation = "subl";
		high_operation = "sbbl";
		break;

	case 5:
		low_operation = "andl";
		high_operation = "andl";
		break;

	case 6:
		low_operation = "orl";
		high_operation = "orl";
		break;

	case 7:
		low_operation = "xorl";
		high_operation = "xorl";
		break;

	default:
		low_operation = "movl";
		high_operation = "movl";
		break;
	}

	i386_emit_atomic8_from_slot(func, module, low_operation, value, 0, "%ebx", out);
	i386_emit_atomic8_from_slot(func, module, high_operation, value, 4, "%ecx", out);

	/* Memory still holding the old value takes the new one; otherwise edx:eax is the value it holds and the loop goes again. */
	i386_emit_atomic8_text(out, "lock cmpxchg8b\t(%esi)");
	i386_emit_atomic8_jump(func, module, "jne", number, out);

	/* The old value is what the access returns. */
	if (inst->operand_count == 4) {
		i386_emit_atomic8_to_slot(func, module, "movl", "%eax", &inst->op[3], 0, out);
		i386_emit_atomic8_to_slot(func, module, "movl", "%edx", &inst->op[3], 4, out);
	}
}

/*
 * Writes a compare-and-exchange: the expected value is read through the expected object's address, the new value is in ecx:ebx,
 * and a failure writes the value found back to the expected object.  The outcome is made in bl before the write-back, since
 * SETcc and the moves leave the flags alone, and ebx is widened after it.  ecx holds the new value's high word during the
 * exchange, so the expected object's address is read from its slot again for the write-back.
 */
static void
i386_emit_atomic8_cmpxchg(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	uint32_t number,
	struct zc_buf *out)
{
	const struct cg_operand *addresses;
	const struct cg_operand *value;
	const struct cg_operand *result;

	addresses = &inst->op[1];
	value = &inst->op[2];
	result = &inst->op[3];

	/* The expected value is read through its address. */
	i386_emit_atomic8_from_slot(func, module, "movl", addresses, 4, "%ecx", out);
	i386_emit_atomic8_text(out, "movl\t(%ecx), %eax");
	i386_emit_atomic8_text(out, "movl\t4(%ecx), %edx");

	/* The new value goes to ecx:ebx and the locked exchange is tried once. */
	i386_emit_atomic8_from_slot(func, module, "movl", value, 0, "%ebx", out);
	i386_emit_atomic8_from_slot(func, module, "movl", value, 4, "%ecx", out);
	i386_emit_atomic8_text(out, "lock cmpxchg8b\t(%esi)");
	i386_emit_atomic8_text(out, "sete\t%bl");

	/* A failure tells the caller what memory held. */
	i386_emit_atomic8_jump(func, module, "je", number, out);
	i386_emit_atomic8_from_slot(func, module, "movl", addresses, 4, "%ecx", out);
	i386_emit_atomic8_text(out, "movl\t%eax, (%ecx)");
	i386_emit_atomic8_text(out, "movl\t%edx, 4(%ecx)");
	i386_emit_atomic8_label(func, module, number, out);

	/* The outcome is 1 when it succeeded and 0 when not. */
	i386_emit_atomic8_text(out, "movzbl\t%bl, %ebx");
	i386_emit_atomic8_to_slot(func, module, "movl", "%ebx", result, 0, out);
}

/* Writes the label of an expansion, a colon and a newline after it. */
static void
i386_emit_atomic8_label(
	const struct cg_func *func,
	const struct ir_module *module,
	uint32_t number,
	struct zc_buf *out)
{
	uint32_t func_symbol;

	/* The labels are numbered by the function's symbol and the order of the expansion. */
	func_symbol = ir_symbol_find(module, func->name);
	cg_emit_local_label(module, func_symbol, 'a', number, out);
	zc_buf_puts(out, ":\n");
}

/* Writes a jump to the label of an expansion. */
static void
i386_emit_atomic8_jump(
	const struct cg_func *func,
	const struct ir_module *module,
	const char *mnemonic,
	uint32_t number,
	struct zc_buf *out)
{
	uint32_t func_symbol;

	/* The mnemonic, then the label. */
	func_symbol = ir_symbol_find(module, func->name);
	zc_buf_putc(out, '\t');
	zc_buf_puts(out, mnemonic);
	zc_buf_putc(out, '\t');
	cg_emit_local_label(module, func_symbol, 'a', number, out);
	zc_buf_putc(out, '\n');
}

/* Writes one line of the expansion: a tab, the text and a newline. */
static void
i386_emit_atomic8_text(
	struct zc_buf *out,
	const char *text)
{
	/* The text is the mnemonic, a tab and the operands. */
	zc_buf_putc(out, '\t');
	zc_buf_puts(out, text);
	zc_buf_putc(out, '\n');
}

/* Writes an instruction that reads a word of a slot into a register: the slot moved by extra bytes is the source. */
static void
i386_emit_atomic8_from_slot(
	const struct cg_func *func,
	const struct ir_module *module,
	const char *mnemonic,
	const struct cg_operand *slot,
	int64_t extra,
	const char *reg,
	struct zc_buf *out)
{
	struct cg_operand moved;

	/* The mnemonic, the moved slot, then the register. */
	moved = *slot;
	moved.u.mem.disp += extra;
	zc_buf_putc(out, '\t');
	zc_buf_puts(out, mnemonic);
	zc_buf_putc(out, '\t');
	i386_emit_operand(func, module, &moved, out);
	zc_buf_puts(out, ", ");
	zc_buf_puts(out, reg);
	zc_buf_putc(out, '\n');
}

/* Writes an instruction that writes a register to a word of a slot: the slot moved by extra bytes is the destination. */
static void
i386_emit_atomic8_to_slot(
	const struct cg_func *func,
	const struct ir_module *module,
	const char *mnemonic,
	const char *reg,
	const struct cg_operand *slot,
	int64_t extra,
	struct zc_buf *out)
{
	struct cg_operand moved;

	/* The mnemonic, the register, then the moved slot. */
	moved = *slot;
	moved.u.mem.disp += extra;
	zc_buf_putc(out, '\t');
	zc_buf_puts(out, mnemonic);
	zc_buf_putc(out, '\t');
	zc_buf_puts(out, reg);
	zc_buf_puts(out, ", ");
	i386_emit_operand(func, module, &moved, out);
	zc_buf_putc(out, '\n');
}

/* Writes the instruction that moves esp by the amount: a subtract for a negative one, an add for the rest. */
static void
i386_emit_stack_adjust(
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	int64_t amount;

	/* The amount is the distance esp moves: negative is down. */
	amount = inst->op[0].u.imm;
	if (amount < 0) {
		zc_buf_puts(out, "\tsubl\t$");
		i386_emit_number(out, -amount);
	} else {
		zc_buf_puts(out, "\taddl\t$");
		i386_emit_number(out, amount);
	}

	zc_buf_puts(out, ", %esp\n");
}

/* Writes the operands of an instruction in the reverse of the MIR order, after a tab. */
static void
i386_emit_reversed(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_inst *inst,
	struct zc_buf *out)
{
	unsigned position;

	/* The source operands come first and the destination last. */
	for (position = inst->operand_count;
	     position > 0;
	     position--) {
		if (position == inst->operand_count)
			zc_buf_putc(out, '\t');
		else
			zc_buf_puts(out, ", ");

		i386_emit_operand(func, module, &inst->op[position - 1], out);
	}
}

/* Writes one operand in AT&T form. */
static void
i386_emit_operand(
	const struct cg_func *func,
	const struct ir_module *module,
	const struct cg_operand *operand,
	struct zc_buf *out)
{
	uint32_t func_symbol;

	/* Picks the form by the kind of operand. */
	switch (operand->kind) {
	case CG_OPD_REG:
		i386_emit_register(out, operand->u.reg, operand->size);
		break;

	case CG_OPD_IMM:
		zc_buf_putc(out, '$');
		i386_emit_number(out, operand->u.imm);
		break;

	case CG_OPD_MEM:
		i386_emit_memory(module, &operand->u.mem, out);
		break;

	case CG_OPD_SYM:
		/* The address of a symbol used as a value is an immediate. */
		zc_buf_putc(out, '$');
		i386_emit_symbol(module, operand->u.sym.symbol, operand->u.sym.addend, operand->u.sym.ref, 0, out);
		break;

	case CG_OPD_BLOCK:
		/* The label of a block is numbered by the symbol of the function that owns it. */
		func_symbol = ir_symbol_find(module, func->name);
		if (func_symbol == IR_NONE)
			zc_internal_error(__FILE__, __LINE__, "function without a symbol");

		cg_emit_block_label(module, func_symbol, operand->u.block, out);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "empty operand written");
		break;
	}
}

/* Writes a memory operand in AT&T form. */
static void
i386_emit_memory(
	const struct ir_module *module,
	const struct cg_mem *mem,
	struct zc_buf *out)
{
	/* A frame slot has to be an ebp offset by now. */
	if (mem->slot >= 0)
		zc_internal_error(__FILE__, __LINE__, "frame slot left after frame layout");

	/* The thread pointer is the word at %gs:0, written as a thread-local reference to no symbol. */
	if (mem->symbol == 0 && mem->ref == CG_REF_TLS_LE) {
		if (mem->base != CG_REG_NONE || mem->index != CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "thread pointer reference with a register");

		zc_buf_puts(out, "%gs:");
		i386_emit_number(out, mem->disp);
		return;
	}

	/* A symbol is an absolute address with its displacement as an addend; through the table it is an offset from the table pointer in a register. */
	if (mem->symbol != 0) {
		if (mem->ref == CG_REF_GOT && mem->base == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "global offset table reference without a base register");

		/* The offset of a thread-local symbol from the thread pointer is added to a register; the word that holds the offset of one the linker places is read by its absolute address. */
		if (mem->ref == CG_REF_TLS_LE && mem->base == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "local-exec reference without a base register");

		if (mem->ref == CG_REF_TLS_IE && (mem->base != CG_REG_NONE || mem->index != CG_REG_NONE))
			zc_internal_error(__FILE__, __LINE__, "initial-exec reference with a register");

		/* The pair of words of a general-dynamic symbol is named from the table's start in ebx, as the index of an operand with no base. */
		if (mem->ref == CG_REF_TLS_GD && (mem->base != CG_REG_NONE || mem->index != I386_EBX || mem->scale != 1))
			zc_internal_error(__FILE__, __LINE__, "general-dynamic reference without ebx as its index");

		if (mem->ref != CG_REF_PCREL && mem->ref != CG_REF_GOT && mem->ref != CG_REF_TLS_LE && mem->ref != CG_REF_TLS_IE && mem->ref != CG_REF_TLS_GD)
			zc_internal_error(__FILE__, __LINE__, "symbol memory with a reference kind that has no text yet");

		/* A symbol with ebx as its base is a distance from the global offset table, whose start ebx holds. */
		i386_emit_symbol(module, mem->symbol, mem->disp, mem->ref, module->pic && mem->base == I386_EBX && mem->ref == CG_REF_PCREL, out);
	} else if (mem->disp != 0 || (mem->base == CG_REG_NONE && mem->index == CG_REG_NONE)) {
		/* The displacement is left out when it is zero and a register carries the address. */
		i386_emit_number(out, mem->disp);
	}

	/* A memory operand with no register is an absolute address, written as the displacement alone. */
	if (mem->base == CG_REG_NONE && mem->index == CG_REG_NONE)
		return;

	/* The registers: the base, then the index with its scale. */
	zc_buf_putc(out, '(');
	if (mem->base != CG_REG_NONE) {
		zc_buf_putc(out, '%');
		zc_buf_puts(out, i386_register_name(mem->base, 4));
	}

	if (mem->index != CG_REG_NONE) {
		zc_buf_puts(out, ",%");
		zc_buf_puts(out, i386_register_name(mem->index, 4));
		zc_buf_printf(out, ",%u", mem->scale);
	}

	zc_buf_putc(out, ')');
}

/* Writes a symbol reference with its PLT or GOT modifier. */
static void
i386_emit_symbol(
	const struct ir_module *module,
	uint32_t symbol,
	int64_t addend,
	enum cg_sym_ref ref,
	int from_table,
	struct zc_buf *out)
{
	/* The name of the symbol comes first. */
	cg_emit_symbol_name(module, symbol, out);

	/* Names the relocation the reference needs, which the assembler turns into the right type. */
	switch (ref) {
	case CG_REF_PCREL:
		/* A direct reference: the address the linker gives the symbol, or its distance from the table. */
		if (from_table)
			zc_buf_puts(out, "@GOTOFF");
		break;
	case CG_REF_CALL:
		zc_buf_puts(out, "@PLT");
		break;
	case CG_REF_GOT:
		zc_buf_puts(out, "@GOT");
		break;
	case CG_REF_TLS_LE:
		zc_buf_puts(out, "@NTPOFF");
		break;
	case CG_REF_TLS_IE:
		zc_buf_puts(out, "@INDNTPOFF");
		break;
	case CG_REF_TLS_GD:
		zc_buf_puts(out, "@TLSGD");
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "unknown symbol reference kind");
		break;
	}

	/* A nonzero addend follows with its sign. */
	if (addend > 0) {
		zc_buf_putc(out, '+');
		i386_emit_number(out, addend);
	} else if (addend < 0) {
		i386_emit_number(out, addend);
	}
}

/*
 * Writes the jump table that follows a table jump.
 *
 * The jump reads the address of its target from the table, indexed by the
 * register, and the table holds the absolute addresses of the blocks.
 */
static void
i386_emit_jump_table(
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
	func_symbol = ir_symbol_find(module, func->name);
	if (func_symbol == IR_NONE)
		zc_internal_error(__FILE__, __LINE__, "function without a symbol");

	/* Jumps through the table entry the index selects.  Position-independent code keeps in the table the distances of the blocks from the global offset table, and the index register, which nothing reads after the jump, takes the entry and the table's start. */
	if (module->pic) {
		zc_buf_puts(out, "\tmovl\t");
		cg_emit_local_label(module, func_symbol, 'j', table_number, out);
		zc_buf_printf(out, "@GOTOFF(%%ebx,%%%s,4), %%%s\n", i386_register_name(jump->op[0].u.reg, 4), i386_register_name(jump->op[0].u.reg, 4));
		zc_buf_printf(out, "\taddl\t%%ebx, %%%s\n", i386_register_name(jump->op[0].u.reg, 4));
		zc_buf_printf(out, "\tjmp\t*%%%s\n", i386_register_name(jump->op[0].u.reg, 4));
	} else {
		zc_buf_puts(out, "\tjmp\t*");
		cg_emit_local_label(module, func_symbol, 'j', table_number, out);
		zc_buf_printf(out, "(,%%%s,4)\n", i386_register_name(jump->op[0].u.reg, 4));
	}

	/* The table: 4-byte entries, each the address of a block (or its distance from the table in position-independent code). */
	zc_buf_puts(out, "\t.p2align\t2\n");
	cg_emit_local_label(module, func_symbol, 'j', table_number, out);
	zc_buf_puts(out, ":\n");
	for (entry_number = first + 1;
	     entry_number < cg_inst_count(block);
	     entry_number++) {
		entry = cg_inst_at(block, (uint32_t)entry_number);
		if (entry->opcode != I386_JT_TARGET)
			break;

		zc_buf_puts(out, "\t.long\t");
		cg_emit_block_label(module, func_symbol, entry->op[0].u.block, out);
		if (module->pic)
			zc_buf_puts(out, "@GOTOFF");

		zc_buf_putc(out, '\n');
	}
}

/* Returns the AT&T suffix of an operand size. */
static const char *
i386_size_suffix(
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

/* Returns the suffix of an x87 floating-point memory operand: single or double (long double is a double on this target). */
static const char *
i386_x87_suffix(
	unsigned size)
{
	/* The letters are s and l for 4 and 8 bytes. */
	switch (size) {
	case 4:
		return "s";
	case 8:
		return "l";
	default:
		zc_internal_error(__FILE__, __LINE__, "x87 operand size has no suffix");
		return NULL;
	}
}

/* Returns the suffix of an x87 integer memory operand: word, long or quad. */
static const char *
i386_x87_integer_suffix(
	unsigned size)
{
	/* The suffixes are s, l and ll for 2, 4 and 8 bytes. */
	switch (size) {
	case 2:
		return "s";
	case 4:
		return "l";
	case 8:
		return "ll";
	default:
		zc_internal_error(__FILE__, __LINE__, "x87 integer operand size has no suffix");
		return NULL;
	}
}

/* Builds a mnemonic from a base and up to two suffixes in the shared text and returns it. */
static const char *
i386_join_mnemonic(
	const char *base,
	const char *suffix_first,
	const char *suffix_second)
{
	size_t length;

	/* Writes the base, then each suffix that is present. */
	length = strlen(base);
	if (length >= sizeof(i386_mnemonic_text))
		zc_internal_error(__FILE__, __LINE__, "mnemonic too long");

	memcpy(i386_mnemonic_text, base, length);
	i386_mnemonic_text[length] = '\0';
	if (suffix_first != NULL) {
		if (length + strlen(suffix_first) >= sizeof(i386_mnemonic_text))
			zc_internal_error(__FILE__, __LINE__, "mnemonic too long");

		strcat(i386_mnemonic_text, suffix_first);
	}

	if (suffix_second != NULL) {
		if (strlen(i386_mnemonic_text) + strlen(suffix_second) >= sizeof(i386_mnemonic_text))
			zc_internal_error(__FILE__, __LINE__, "mnemonic too long");

		strcat(i386_mnemonic_text, suffix_second);
	}

	/* Succeeded: the shared text, valid until the next call. */
	return i386_mnemonic_text;
}

/* Writes a signed decimal number, which also holds the most negative 64-bit value. */
static void
i386_emit_number(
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

/* Writes a register with its '%' and its name at the access size. */
static void
i386_emit_register(
	struct zc_buf *out,
	cg_reg reg,
	unsigned size)
{
	/* A virtual register that survived allocation is a fault of the allocator. */
	if (reg >= CG_VREG_BASE)
		zc_internal_error(__FILE__, __LINE__, "virtual register left after allocation");

	zc_buf_putc(out, '%');
	zc_buf_puts(out, i386_register_name(reg, size));
}
