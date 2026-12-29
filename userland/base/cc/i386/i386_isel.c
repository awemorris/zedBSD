/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for i386: IR into MIR over virtual registers.
 *
 * Values that the calling convention or an instruction fixes in a register
 * (results, the dividend of idiv, shift counts, byte stores) are copied into
 * that physical register right around the instruction; two-address
 * instructions copy their first source into the destination first.  A
 * 64-bit integer and a software-floating double live in two virtual
 * registers (the low half and the high half); a hardware-floating value
 * lives in a frame slot, since the x87 stack is empty between instructions.
 * Every argument travels on the stack, so no argument register is ever
 * fixed.
 *
 * A virtual register is one 32-bit register.  Narrow integers keep
 * undefined upper bits: an operation that cares extends first, and the
 * arithmetic that does not (add, multiply, shift left) works on the whole
 * register.  Only eax, ecx, edx and ebx have byte forms, so a byte is never
 * read from or written to an allocatable register directly: a byte store
 * goes through edx and a comparison result through al.
 *
 * Every MIR block of a function is a straight run ending in terminators.
 * Block 0 is the entry, which copies the parameters out of their stack
 * places and jumps to the MIR block of IR block 0; IR block i is MIR block
 * i + 1, and the blocks a lowering needs on the way (switch tables and
 * chains) follow them.
 *
 * Operands are written destination first.  The size of a register operand is
 * the width of the access (4 unless a byte or a half is named), and the size
 * of a memory operand is the width of the access.
 *
 * Only the general registers are allocated.  esi and edi are the spill
 * scratch registers, and ebx is the global offset table pointer in code that
 * is position independent, so that table of allocatable registers is a
 * second table.
 *
 * Position-independent code reaches a symbol bound in the module (a static
 * or a hidden definition) as its distance from the start of the global
 * offset table, which ebx holds (an operand with ebx as its base, written
 * name@GOTOFF), and any other symbol through its slot of the table
 * (name@GOT(%ebx)), whose word is the address.  A call to a symbol bound
 * here is direct; any other goes through the PLT, which needs ebx to hold the
 * table's start at the call.  A function that reaches the table begins with
 * GOT_BASE, which the emitter writes as a call to the next instruction, a pop
 * of its address into ebx and the addition of the distance to the table;
 * ebx is saved and restored like any callee-saved register.  A function that
 * does not reach the table does not set ebx up.  Code that is not position
 * independent calls every symbol directly (R_386_PC32), as it never sets ebx up.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "i386/i386.h"

/* A copy or fill of at most this many bytes is written out inline; a larger one calls memcpy or memset. */
#define I386_INLINE_BLOCK_LIMIT		32U

/* The most values a jump table may have, and the largest span of case values it may cover. */
#define I386_JUMP_TABLE_LIMIT		65536U

/* The offset of the first argument from ebp: the saved ebp and the return address come first. */
#define I386_ARGUMENT_OFFSET		8

/* The size of the frame slot of one hardware-floating value: a double. */
#define I386_FP_SLOT_SIZE		8U

/* The size of a general register and so of a word of memory. */
#define I386_WORD			4U

/* The alignment the frame keeps for its slots: a caller keeps esp only a multiple of 4. */
#define I386_SLOT_ALIGN			4U

/* The largest alignment of a stack allocation that is rounded up in the block. */
#define I386_ALLOCA_ALIGN_LIMIT		16U

/*
 * The general registers allocation may use in code that does not reserve ebx, in preference order:
 * the caller-saved ones first so that a leaf function saves nothing.
 * esp and ebp are the stack and frame pointers; esi and edi are the spill scratch registers.
 */
static const cg_reg i386_gpr_allocatable[] = {
	I386_EAX, I386_ECX, I386_EDX, I386_EBX,
	CG_REG_NONE
};

/*
 * The general registers allocation may use in position-independent code:
 * ebx holds the global offset table pointer, so only the caller-saved ones remain.
 */
static const cg_reg i386_gpr_allocatable_pic[] = {
	I386_EAX, I386_ECX, I386_EDX,
	CG_REG_NONE
};

/*
 * The two general registers reserved for spill reloads.
 * They are the callee-saved esi and edi, since only three caller-saved registers exist
 * and division, shifts and calls need them fixed.
 */
static const cg_reg i386_gpr_scratch[] = {
	I386_ESI, I386_EDI, CG_REG_NONE
};

/*
 * The registers an asm operand of any register takes when the allocatable ones are all used: the spill scratch registers,
 * which only hold a value inside one instruction.  They have no byte form.
 */
static const cg_reg i386_asm_extra[] = {
	I386_ESI, I386_EDI, CG_REG_NONE
};

/*
 * The register classes of code that does not reserve ebx: the general registers only.
 * ebx, esi and edi survive a call; a spilled value is one word, so it takes 4 bytes.
 *
 * Values referenced: [I386ABI] 1.0, 2.2.1 (Table 2.3: ebx, esi, edi, ebp and esp belong to the caller).
 */
static const struct cg_reg_class i386_classes[1] = {
	{ "gpr", 4, i386_gpr_allocatable, i386_gpr_scratch,
	  ((uint64_t)1 << I386_EBX) | ((uint64_t)1 << I386_ESI) | ((uint64_t)1 << I386_EDI) }
};

/*
 * The register classes of position-independent code: the same, without ebx to allocate.
 */
static const struct cg_reg_class i386_classes_pic[1] = {
	{ "gpr", 4, i386_gpr_allocatable_pic, i386_gpr_scratch,
	  ((uint64_t)1 << I386_EBX) | ((uint64_t)1 << I386_ESI) | ((uint64_t)1 << I386_EDI) }
};

/*
 * The registers every call destroys (caller-saved), CG_REG_NONE-terminated: eax, ecx and edx.
 *
 * Values referenced: [I386ABI] 1.0, 2.2.1 (Table 2.3: eax, ecx and edx belong to the callee).
 */
static const cg_reg i386_call_clobbers[] = {
	I386_EAX, I386_ECX, I386_EDX, CG_REG_NONE
};

/*
 * The registers a call may write as results: eax and edx.
 *
 * Values referenced: [I386ABI] 1.0, 2.2.1 "Returning Values" (eax, and edx:eax for 64 bits).
 */
static const cg_reg i386_call_results[] = {
	I386_EAX, I386_EDX, CG_REG_NONE
};

/*
 * The implicit uses of a return, by the mask of eax (1) and edx (2), each terminated.
 */
static const cg_reg i386_return_uses[4][3] = {
	{ CG_REG_NONE, CG_REG_NONE, CG_REG_NONE },
	{ I386_EAX, CG_REG_NONE, CG_REG_NONE },
	{ I386_EDX, CG_REG_NONE, CG_REG_NONE },
	{ I386_EAX, I386_EDX, CG_REG_NONE }
};

/*
 * The registers a return that pops its hidden pointer reads: eax, which holds the result's address.
 */
static const cg_reg i386_pop_return_uses[] = {
	I386_EAX, CG_REG_NONE
};

/*
 * The registers the call that finds a thread-local block reads: eax, which holds the address of the symbol's pair of words.
 */
static const cg_reg i386_tls_call_uses[] = {
	I386_EAX, CG_REG_NONE
};

/* The registers regparm passes arguments in, in order. */
static const cg_reg i386_regparm_registers[3] = {
	I386_EAX, I386_EDX, I386_ECX
};

/* The registers a call of regparm reads, by how many carry arguments, each terminated. */
static const cg_reg i386_regparm_uses[4][4] = {
	{ CG_REG_NONE, CG_REG_NONE, CG_REG_NONE, CG_REG_NONE },
	{ I386_EAX, CG_REG_NONE, CG_REG_NONE, CG_REG_NONE },
	{ I386_EAX, I386_EDX, CG_REG_NONE, CG_REG_NONE },
	{ I386_EAX, I386_EDX, I386_ECX, CG_REG_NONE }
};

/*
 * The registers the 64-bit compare-and-exchange reads: the expected value in edx:eax and the new one in ecx:ebx.
 */
static const cg_reg i386_cmpxchg8b_uses[] = {
	I386_EAX, I386_EDX, I386_EBX, I386_ECX, CG_REG_NONE
};

/*
 * The registers the 64-bit compare-and-exchange writes: the old value in edx:eax.
 */
static const cg_reg i386_cmpxchg8b_defs[] = {
	I386_EAX, I386_EDX, CG_REG_NONE
};

/*
 * The registers the expansion of an 8-byte atomic access uses: the compare-and-exchange's two pairs, the address in esi, and the
 * byte flag in the low part of ebx.
 */
static const cg_reg i386_atomic8_clobbers[] = {
	I386_EAX, I386_ECX, I386_EDX, I386_EBX, I386_ESI, CG_REG_NONE
};

/*
 * The registers a widening multiply reads and writes: eax is read, edx:eax is written.
 */
static const cg_reg i386_mul_uses[] = {
	I386_EAX, CG_REG_NONE
};

/*
 * IR integer comparison condition (enum ir_cond from IR_EQ) -> x86 condition code.
 *
 * Values referenced: [SDM1] Vol.1 appendix B "EFLAGS Condition Codes" (E, NE, L, LE, G, GE, B, BE, A, AE).
 */
static const unsigned char i386_icmp_condition[10] = {
	I386_CC_E, I386_CC_NE, I386_CC_L, I386_CC_LE, I386_CC_G, I386_CC_GE,
	I386_CC_B, I386_CC_BE, I386_CC_A, I386_CC_AE
};

/*
 * The code generator of i386 for code that does not need the global offset table.
 */
const struct cg_target_ops i386_cg_target_ops = {
	&zc_target_i386,
	1,
	i386_classes,
	i386_lower_function,
	i386_operand_info,
	i386_successors,
	i386_spill_code,
	i386_finish_frame,
	i386_emit_body,
	i386_register_name,
	NULL,
	NULL
};

/*
 * The code generator of i386 for position-independent code, which keeps ebx for the global offset table pointer.
 */
const struct cg_target_ops i386_cg_target_ops_pic = {
	&zc_target_i386,
	1,
	i386_classes_pic,
	i386_lower_function,
	i386_operand_info,
	i386_successors,
	i386_spill_code,
	i386_finish_frame,
	i386_emit_body,
	i386_register_name,
	NULL,
	NULL
};

static int i386_is_pair_hard(enum ir_type type);
static int i386_is_pair_soft(enum ir_type type);
static unsigned i386_word_count(enum ir_type type);
static int i386_in_fp_slot(const struct i386_isel *isel, enum ir_type type);
static void i386_count_uses(struct i386_isel *isel);
static void i386_note_use(unsigned *use_count, const struct ir_operand *operand);
static int i386_foldable_address(const struct i386_isel *isel, const struct ir_inst *inst);
static int i386_slot_overaligned(const struct i386_isel *isel, uint32_t ir_slot);
static void i386_round_slot_address(struct i386_isel *isel, uint32_t ir_slot, cg_reg result);
static void i386_map_registers(struct i386_isel *isel);
static void i386_lower_entry(struct i386_isel *isel);
static void i386_lower_block(struct i386_isel *isel, const struct ir_block *block);
static void i386_lower_inst(struct i386_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static int i386_branch_fused(const struct i386_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static cg_reg i386_new_register(struct i386_isel *isel);
static struct cg_inst *i386_append(struct i386_isel *isel, uint32_t opcode, unsigned operand_count);
static void i386_emit0(struct i386_isel *isel, uint32_t opcode);
static void i386_emit1(struct i386_isel *isel, uint32_t opcode, struct cg_operand first);
static void i386_emit2(struct i386_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
static void i386_emit3(struct i386_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third);
static uint32_t i386_new_block(struct i386_isel *isel);
static uint32_t i386_ir_block(const struct i386_isel *isel, uint32_t block);
static int64_t i386_sign_extend(uint64_t value, unsigned size);
static int64_t i386_constant_word(uint64_t bits, enum ir_type type, unsigned word);
static void i386_move_constant(struct i386_isel *isel, cg_reg dst, int64_t value);
static struct cg_operand i386_value(struct i386_isel *isel, const struct ir_operand *operand, enum ir_type type);
static struct cg_operand i386_register_value(struct i386_isel *isel, const struct ir_operand *operand, enum ir_type type);
static struct cg_operand i386_result_word(const struct i386_isel *isel, ir_vreg vreg, unsigned word);
static struct cg_operand i386_source_word(struct i386_isel *isel, const struct ir_operand *operand, enum ir_type type, unsigned word);
static void i386_move_word(struct i386_isel *isel, struct cg_operand dst, struct cg_operand src);
static cg_reg i386_widen(struct i386_isel *isel, const struct ir_operand *operand, enum ir_type type, int is_signed);
static struct cg_operand i386_memory_at(const struct cg_operand *memory, int64_t extra, unsigned size);
static cg_reg i386_memory_address(struct i386_isel *isel, const struct cg_operand *memory);
static struct cg_operand i386_address(struct i386_isel *isel, const struct ir_operand *base, int64_t offset, unsigned size);
static void i386_lower_global_address(struct i386_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
static void i386_lower_tls_address(struct i386_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
static int i386_is_tls_call_target(const struct cg_operand *operand);
static int i386_symbol_is_local(const struct ir_module *module, uint32_t symbol);
static struct cg_operand i386_call_target(struct i386_isel *isel, uint32_t symbol);
static struct cg_operand i386_symbol_memory(struct i386_isel *isel, uint32_t symbol, int64_t offset, unsigned size);
static int i386_operand_needs_got(const struct cg_operand *operand);
static void i386_insert_got_base(struct cg_func *func);
static void i386_copy_inline(struct i386_isel *isel, const struct cg_operand *dst, const struct cg_operand *src, uint64_t size);
static void i386_copy_memory(struct i386_isel *isel, const struct cg_operand *dst, const struct cg_operand *src, uint64_t size);
static void i386_store_byte(struct i386_isel *isel, const struct cg_operand *dst, struct cg_operand value);
static void i386_load_value(struct i386_isel *isel, enum ir_type type, ir_vreg result, const struct cg_operand *memory);
static void i386_store_value(struct i386_isel *isel, enum ir_type type, const struct cg_operand *memory, const struct ir_operand *value);
static void i386_put_operand(struct i386_isel *isel, cg_reg dst, struct cg_operand source);
static void i386_lower_copy(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_constant(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_two_address(struct i386_isel *isel, uint32_t opcode, cg_reg result, struct cg_operand first, struct cg_operand second);
static void i386_lower_binary(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_pair_logic(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_unary(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_multiply(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_division(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_shift(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_icmp(struct i386_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
static void i386_lower_int_conversion(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_float(struct i386_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static void i386_lower_load(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_store(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_memcpy(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_memset(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_alloca(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_runtime_call(struct i386_isel *isel, const char *name, const struct cg_operand *first, const struct cg_operand *second, const struct cg_operand *third);
static void i386_lower_call(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_store_argument(struct i386_isel *isel, const struct ir_call_arg *arg, const struct i386_arg_loc *loc);
static void i386_take_call_result(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_regparm_sources(struct i386_isel *isel, const struct ir_inst *inst, const struct ir_call_arg *arg, const struct i386_arg_loc *loc, struct cg_operand *sources);
static void i386_lower_return(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_branch(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_switch(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_switch_table(struct i386_isel *isel, const struct ir_inst *inst, cg_reg value);
static void i386_lower_switch_chain(struct i386_isel *isel, const struct ir_inst *inst, cg_reg value);
static void i386_lower_switch_pair(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_vastart(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_vaarg(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_unsupported(struct i386_isel *isel, const struct ir_inst *inst);
static unsigned i386_atomic_width(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_atomic8(struct i386_isel *isel, const struct ir_inst *inst);
static unsigned i386_atomic8_kind(const struct ir_inst *inst);
static void i386_atomic8_put_value(struct i386_isel *isel, const struct cg_operand *slot, const struct ir_operand *value, enum ir_type type);
static void i386_lower_atomic_load(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_atomic_store(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_atomic_rmw(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_cmpxchg(struct i386_isel *isel, const struct ir_inst *inst);
static void i386_lower_fence(struct i386_isel *isel, const struct ir_inst *inst);
static cg_reg i386_atomic_work_register(struct i386_isel *isel, const struct cg_operand *memory, cg_reg result);
static void i386_atomic_load_accumulator(struct i386_isel *isel, const struct cg_operand *memory, unsigned size);
static cg_reg i386_asm_fixed_register(char letter);
static cg_reg i386_asm_clobber_register(const char *name);
static cg_reg i386_asm_first_free(const cg_reg *table, uint64_t avoid);
static int i386_asm_list_has(const cg_reg *list, cg_reg reg);
static void i386_asm_add(cg_reg *list, cg_reg reg);
static int i386_asm_names_ebx(const struct ir_asm *description, const cg_reg *place);
static int i386_asm_byte_of(const char *text, unsigned number);
static int i386_asm_needs_byte(const struct ir_asm *description, unsigned number);
static int i386_asm_choose_registers(struct i386_isel *isel, const struct ir_inst *inst, cg_reg *place);
static void i386_lower_asm(struct i386_isel *isel, const struct ir_inst *inst);

/*
 * Lowers one IR function into MIR with virtual registers: the calling convention, then each instruction: 0, or -1 after a diagnostic.
 */
int
i386_lower_function(
	struct cg_func *out,
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
{
	struct i386_isel isel;
	unsigned long errors_before;
	uint32_t block_count;
	uint32_t block_number;

	/* Starts the state of this function with the output, the module and no maps yet. */
	memset(&isel, 0, sizeof(isel));
	isel.out = out;
	isel.module = module;
	isel.func = func;
	isel.diag = diag;
	isel.arena = out->arena;
	isel.hidden_return = CG_REG_NONE;
	errors_before = diag->error_count;

	/* Floating point travels in general registers when the module says so. */
	if ((module->features & ZC_FEAT_SOFT_FLOAT) != 0)
		isel.soft_float = 1;

	/* Position-independent code reaches every symbol through the global offset table pointer in ebx. */
	if (module->pic)
		isel.pic = 1;

	/* Counts the uses of each register, then gives every register and slot its machine form. */
	i386_count_uses(&isel);
	i386_map_registers(&isel);

	/* Creates the entry block and then one block for each IR block, so that IR block n is block n + 1. */
	cg_block_new(out);
	isel.block_base = 1;
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		cg_block_new(out);

	/* Copies the parameters out of the places the calling convention put them. */
	isel.current = 0;
	i386_lower_entry(&isel);

	/* Lowers each IR block into its machine block. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		i386_lower_block(&isel, ir_block_at(func, block_number));

	/* The pair map owns a vector that the arena does not. */
	cg_pair_map_free(&isel.pairs);

	/* Reports a function that had a form this lowering cannot do. */
	if (diag->error_count != errors_before)
		return -1;

	/* A function that reaches a symbol through the table makes the table's pointer first. */
	if (isel.pic)
		i386_insert_got_base(out);

	/* Succeeded: the function is in machine form with virtual registers. */
	return 0;
}

/*
 * Reports the uses, definitions, ties, fixed registers, clobbers and terminator, call and copy flags of one MIR instruction.
 */
void
i386_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	unsigned position;
	unsigned mask;

	/* Starts from an instruction that reads nothing, writes nothing and fixes nothing. */
	memset(info, 0, sizeof(*info));
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++)
		info->tied[position] = -1;

	/* Describes the instruction by its opcode. */
	switch (inst->opcode) {
	case I386_MOV:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;

		/* Only a full-width move between two registers may be dropped when both sides share a register. */
		if (inst->op[0].kind == CG_OPD_REG &&
		    inst->op[1].kind == CG_OPD_REG &&
		    inst->op[0].size == 4 &&
		    inst->op[1].size == 4)
			info->is_copy = 1;
		break;

	case I386_MOVSX:
	case I386_MOVZX:
	case I386_IMUL3:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		break;

	case I386_LEA:
	case I386_POP:
	case I386_ALLOCA_ADDR:
		info->flags[0] = CG_DEF;
		break;

	case I386_SETCC:
	case I386_FNSTSW_AX:
		/* The byte or the word is written in the low part of eax. */
		info->flags[0] = CG_DEF;
		info->fixed[0] = I386_EAX;
		break;

	case I386_GOT_BASE:
		/* The global offset table pointer lives in ebx. */
		info->flags[0] = CG_DEF;
		info->fixed[0] = I386_EBX;
		break;

	case I386_ADD:
	case I386_ADC:
	case I386_SUB:
	case I386_SBB:
	case I386_AND:
	case I386_OR:
	case I386_XOR:
	case I386_IMUL2:
	case I386_SHLD:
	case I386_SHRD:
		info->flags[0] = CG_USE | CG_DEF;
		info->flags[1] = CG_USE;
		break;

	case I386_CMP:
	case I386_TEST:
		info->flags[0] = CG_USE;
		info->flags[1] = CG_USE;
		break;

	case I386_NEG:
	case I386_NOT:
		info->flags[0] = CG_USE | CG_DEF;
		break;

	case I386_XCHG:
	case I386_LOCK_XADD:
		info->flags[0] = CG_USE | CG_DEF;

		/* A byte register is one of eax, ecx, edx and ebx: the exchanged byte is in dl. */
		if (inst->op[0].kind == CG_OPD_REG && inst->op[0].size == 1)
			info->fixed[0] = I386_EDX;

		break;

	case I386_SHL:
	case I386_SHR:
	case I386_SAR:
		info->flags[0] = CG_USE | CG_DEF;
		info->flags[1] = CG_USE;

		/* A count in a register must be in cl. */
		if (inst->op[1].kind == CG_OPD_REG)
			info->fixed[1] = I386_ECX;
		break;

	case I386_MUL1:
		/* The factor is read, together with eax; the product goes to edx:eax. */
		info->flags[0] = CG_USE;
		info->implicit_uses = i386_mul_uses;
		info->implicit_defs = i386_call_results;
		break;

	case I386_CLTD:
		/* The sign of eax fills edx. */
		info->flags[0] = CG_DEF;
		info->fixed[0] = I386_EDX;
		info->flags[1] = CG_USE;
		info->fixed[1] = I386_EAX;
		break;

	case I386_IDIV:
	case I386_DIV:
		/* The dividend is edx:eax; the quotient goes to eax and the remainder to edx. */
		info->flags[0] = CG_USE | CG_DEF;
		info->fixed[0] = I386_EAX;
		info->flags[1] = CG_USE | CG_DEF;
		info->fixed[1] = I386_EDX;
		info->flags[2] = CG_USE;
		break;

	case I386_JCC:
	case I386_JMP:
	case I386_JT_TARGET:
		info->is_terminator = 1;
		break;

	case I386_JMP_TABLE:
		/* The index is read; it is dead afterwards, so the jump may use its register. */
		info->flags[0] = CG_USE;
		info->is_terminator = 1;
		break;

	case I386_CALL:
		/* A call through a register reads it; every call destroys the caller-saved registers and leaves a result in eax and edx. */
		info->flags[0] = CG_USE;
		info->clobbers = i386_call_clobbers;
		info->implicit_defs = i386_call_results;
		info->is_call = 1;

		/* The call that finds a thread-local block takes its argument in eax. */
		if (i386_is_tls_call_target(&inst->op[0]))
			info->implicit_uses = i386_tls_call_uses;
		else if (inst->operand_count > 2 && inst->op[2].kind == CG_OPD_IMM)
			info->implicit_uses = i386_regparm_uses[(unsigned)inst->op[2].u.imm & 3U];
		break;

	case I386_RET:
		/* The result registers named by the mask are read by the return. */
		mask = (unsigned)inst->op[0].u.imm & 3U;
		info->implicit_uses = i386_return_uses[mask];
		info->is_terminator = 1;
		break;

	case I386_RET_POP:
		/* The result's address in eax is read by the return that pops the hidden pointer. */
		info->implicit_uses = i386_pop_return_uses;
		info->is_terminator = 1;
		break;

	case I386_PUSH:
		info->flags[0] = CG_USE;
		break;

	case I386_SAHF:
		/* The flags come from ah. */
		info->flags[0] = CG_USE;
		info->fixed[0] = I386_EAX;
		break;

	case I386_SP_ADJUST:
	case I386_FLD:
	case I386_FSTP:
	case I386_FILD:
	case I386_FISTP:
	case I386_FARITH:
	case I386_FCHS:
	case I386_FUCOMPP:
	case I386_FUCOMIP:
	case I386_FPOP:
	case I386_FNSTCW:
	case I386_FLDCW:
	case I386_UD2:
		/* The stack pointer, the x87 stack and memory are touched, but no register is named. */
		break;

	case I386_LOCK_CMPXCHG:
		/* The expected value is in eax and the old value comes back there. */
		info->flags[0] = CG_USE | CG_DEF;
		info->fixed[0] = I386_EAX;
		info->flags[1] = CG_USE;

		/* The new byte is in dl: the compared byte is in al, and the other registers of the allocator have no byte form in the position-independent table. */
		if (inst->op[1].kind == CG_OPD_REG && inst->op[1].size == 1)
			info->fixed[1] = I386_EDX;

		break;

	case I386_LOCK_CMPXCHG8B:
		/* The expected value is in edx:eax and the new one in ecx:ebx. */
		info->implicit_uses = i386_cmpxchg8b_uses;
		info->implicit_defs = i386_cmpxchg8b_defs;
		break;

	case I386_ATOMIC8:
		/* Everything it touches is in frame slots; it uses the four registers of the compare-and-exchange and esi. */
		info->clobbers = i386_atomic8_clobbers;
		break;

	case I386_ASM:
		/* An inline assembly statement reads, writes and destroys the registers its description lists, as a call does. */
		if (inst->inline_asm == NULL)
			zc_internal_error(__FILE__, __LINE__, "asm instruction without its description");

		info->implicit_uses = inst->inline_asm->uses;
		info->implicit_defs = inst->inline_asm->defs;
		info->clobbers = inst->inline_asm->clobbers;
		break;

	case I386_LOCK_ARITH:
		/* The memory is the first operand, the value the second and the operation (AND, OR or XOR) the third. */
		info->flags[1] = CG_USE;

		/* A byte in a register is dl. */
		if (inst->op[1].kind == CG_OPD_REG && inst->op[1].size == 1)
			info->fixed[1] = I386_EDX;

		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "unknown MIR opcode");
		break;
	}
}

/*
 * Appends the blocks one terminator can reach.
 */
void
i386_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	uint32_t *slot;

	/* A conditional jump reaches its target; the jump after it reaches the other. */
	if (terminator->opcode == I386_JCC) {
		slot = zc_vec_push(succs);
		*slot = terminator->op[1].u.block;
		return;
	}

	/* A jump and a jump-table entry reach their target. */
	if (terminator->opcode == I386_JMP || terminator->opcode == I386_JT_TARGET) {
		slot = zc_vec_push(succs);
		*slot = terminator->op[0].u.block;
		return;
	}

	/* The jump that reads the table index and the returns reach nothing themselves: the entries after the jump name the targets. */
	if (terminator->opcode == I386_JMP_TABLE || terminator->opcode == I386_RET || terminator->opcode == I386_RET_POP)
		return;

	/* Any other instruction is not a terminator. */
	zc_internal_error(__FILE__, __LINE__, "successors of an instruction that is not a terminator");
}

/* Tells whether a type lives in a register pair when floating point is done by the x87: only a 64-bit integer does. */
static int
i386_is_pair_hard(
	enum ir_type type)
{
	/* Only the 64-bit integer is split in two registers. */
	if (type == IR_I64)
		return 1;

	return 0;
}

/* Tells whether a type lives in a register pair when floating point is done in software: a 64-bit integer or a double. */
static int
i386_is_pair_soft(
	enum ir_type type)
{
	/* A 64-bit integer is split in two registers. */
	if (type == IR_I64)
		return 1;

	/* A double is two integer words. */
	if (type == IR_F64)
		return 1;

	return 0;
}

/* Returns how many words of 32 bits a value of a type takes: two for 64 bits, else one. */
static unsigned
i386_word_count(
	enum ir_type type)
{
	/* A 64-bit integer and a double take two words. */
	if (type == IR_I64 || type == IR_F64)
		return 2;

	return 1;
}

/* Tells whether a value of a type lives in a frame slot: a float or double when the x87 does the floating point. */
static int
i386_in_fp_slot(
	const struct i386_isel *isel,
	enum ir_type type)
{
	/* With software floating point the values are in general registers. */
	if (isel->soft_float)
		return 0;

	/* The x87 stack is empty between instructions, so a value waits in memory. */
	if (type == IR_F32 || type == IR_F64)
		return 1;

	return 0;
}

/* Adds one operand's register to the use counts. */
static void
i386_note_use(
	unsigned *use_count,
	const struct ir_operand *operand)
{
	/* Only a register operand is a use of a register. */
	if (operand->kind == IR_OPD_VREG)
		use_count[operand->u.vreg]++;
}

/* Returns whether an IR slot is aligned to more than the frame keeps, so its address is rounded up where it is used. */
static int
i386_slot_overaligned(
	const struct i386_isel *isel,
	uint32_t ir_slot)
{
	const struct ir_slot *slot;

	/* A slot that has no place in the frame has no address to round. */
	slot = ir_slot_at(isel->func, ir_slot);
	if (slot->size == 0)
		return 0;

	/* Succeeded: whether the alignment is more than the frame keeps. */
	return slot->align > I386_SLOT_ALIGN;
}

/*
 * Puts the address of an over-aligned slot, rounded up to its alignment, in a register.
 *
 * The slot has the alignment less 4 bytes more than its size, and its start is a multiple of 4, so the
 * rounded address plus the size stays inside the slot.
 */
static void
i386_round_slot_address(
	struct i386_isel *isel,
	uint32_t ir_slot,
	cg_reg result)
{
	const struct ir_slot *slot;

	/* The start of the slot, rounded up to the alignment. */
	slot = ir_slot_at(isel->func, ir_slot);
	i386_emit2(isel, I386_LEA, cg_opd_reg(result, 4), cg_opd_slot((uint32_t)isel->slot_map[ir_slot], 0, 4));
	i386_emit2(isel, I386_ADD, cg_opd_reg(result, 4), cg_opd_imm((int64_t)slot->align - 1, 4));
	i386_emit2(isel, I386_AND, cg_opd_reg(result, 4), cg_opd_imm(-(int64_t)slot->align, 4));
}

/* Tells whether a definition can be folded into the address of the one load or store that uses it. */
static int
i386_foldable_address(
	const struct i386_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_symbol *symbol;

	/* The address of a slot is a constant offset from the frame, unless the slot's address has to be rounded up. */
	if (inst->op == IR_SLOTADDR)
		return !i386_slot_overaligned(isel, inst->slot);

	/* Anything else must be the address of a symbol that is not thread-local: it is an absolute address. */
	if (inst->op != IR_GLOBALADDR)
		return 0;

	if (inst->a[0].kind != IR_OPD_GLOBAL)
		return 0;

	symbol = ir_symbol_at(isel->module, inst->a[0].u.global.symbol);
	if (symbol->thread_local)
		return 0;

	/* In position-independent code a symbol another module may replace has its address in a slot of the table, which a load makes. */
	if (isel->pic && !i386_symbol_is_local(isel->module, inst->a[0].u.global.symbol))
		return 0;

	/* Succeeded: the address is a constant of the link (or its distance from the table is). */
	return 1;
}

/* Counts the uses of every IR register of the function and finds the addresses that fold into a load or store. */
static void
i386_count_uses(
	struct i386_isel *isel)
{
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_param *param;
	unsigned *definition_count;
	const struct ir_inst **definition;
	uint32_t *definition_block;
	size_t register_total;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned number;
	unsigned operand_number;
	ir_vreg address;
	int foldable;

	func = isel->func;
	register_total = (size_t)func->vreg_count + 1;

	/* Makes the tables indexed by IR register. */
	isel->use_count = zc_arena_alloc(isel->arena, register_total * sizeof(unsigned), sizeof(unsigned));
	isel->folded_address = zc_arena_alloc(isel->arena, register_total * sizeof(const struct ir_inst *), sizeof(const struct ir_inst *));
	definition_count = zc_arena_alloc(isel->arena, register_total * sizeof(unsigned), sizeof(unsigned));
	definition = zc_arena_alloc(isel->arena, register_total * sizeof(const struct ir_inst *), sizeof(const struct ir_inst *));
	definition_block = zc_arena_alloc(isel->arena, register_total * sizeof(uint32_t), sizeof(uint32_t));

	/* A scalar parameter is defined at the entry. */
	for (number = 0;
	     number < func->params.count;
	     number++) {
		param = ir_param_at(func, number);
		if (param->type != IR_BLK)
			definition_count[param->vreg]++;
	}

	/* Counts every use and every definition. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);

			/* The three operands of the instruction. */
			for (operand_number = 0;
			     operand_number < 3;
			     operand_number++)
				i386_note_use(isel->use_count, &inst->a[operand_number]);

			/* A call also reads its callee, its arguments and the address its result goes to. */
			if (inst->op == IR_CALL) {
				i386_note_use(isel->use_count, &inst->call->callee);
				i386_note_use(isel->use_count, &inst->call->ret_address);
				for (number = 0;
				     number < inst->call->arg_count;
				     number++)
					i386_note_use(isel->use_count, &inst->call->args[number].value);
			}

			/* An asm statement reads its operands. */
			if (inst->op == IR_ASM && inst->inline_asm != NULL) {
				for (number = 0;
				     number < inst->inline_asm->operand_count;
				     number++)
					i386_note_use(isel->use_count, &inst->inline_asm->operands[number].value);
			}

			/* Remembers where the register is defined. */
			if (inst->result != 0) {
				definition_count[inst->result]++;
				definition[inst->result] = inst;
				definition_block[inst->result] = block_number;
			}
		}
	}

	/* A register defined once, in the block that uses it once as the address of a load or store, needs no register of its own. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op != IR_LOAD && inst->op != IR_STORE)
				continue;

			if (inst->a[0].kind != IR_OPD_VREG)
				continue;

			address = inst->a[0].u.vreg;
			if (definition[address] == NULL)
				continue;

			if (definition_count[address] != 1 || isel->use_count[address] != 1)
				continue;

			if (definition_block[address] != block_number)
				continue;

			foldable = i386_foldable_address(isel, definition[address]);
			if (foldable)
				isel->folded_address[address] = definition[address];
		}
	}
}

/* Gives every IR register its machine form (a register, a pair or a slot) and every IR slot a machine slot. */
static void
i386_map_registers(
	struct i386_isel *isel)
{
	const struct ir_func *func;
	const struct ir_slot *ir_slot;
	enum ir_type type;
	size_t register_total;
	uint64_t slot_size;
	uint32_t slot_count;
	unsigned slot_align;
	uint32_t slot_number;
	uint32_t register_number;
	int in_pair;
	int in_slot;

	func = isel->func;
	register_total = (size_t)func->vreg_count + 1;
	slot_count = (uint32_t)func->slots.count;

	/* Makes the maps; a register that lives in a pair or a slot has no entry in the register map. */
	isel->vreg_map = zc_arena_alloc(isel->arena, register_total * sizeof(cg_reg), sizeof(cg_reg));
	isel->fp_slot = zc_arena_alloc(isel->arena, register_total * sizeof(int32_t), sizeof(int32_t));
	isel->slot_map = zc_arena_alloc(isel->arena, ((size_t)slot_count + 1) * sizeof(int32_t), sizeof(int32_t));

	/* Gives the 64-bit values their two halves, and those of a double too when floating point is in software. */
	if (isel->soft_float)
		cg_pair_map_init(&isel->pairs, isel->out, func, I386_CLASS_GPR, i386_is_pair_soft);
	else
		cg_pair_map_init(&isel->pairs, isel->out, func, I386_CLASS_GPR, i386_is_pair_hard);

	/* Creates the frame slots first and in order, so that IR slot n is machine slot n. */
	for (slot_number = 0;
	     slot_number < slot_count;
	     slot_number++) {
		ir_slot = ir_slot_at(func, slot_number);
		slot_size = ir_slot->size;
		slot_align = ir_slot->align;

		/* ebp is only a multiple of 4, so a slot aligned to more than 4 gets room to round its address up to the alignment. */
		if (slot_align > I386_SLOT_ALIGN && slot_size != 0) {
			slot_size += slot_align - I386_SLOT_ALIGN;
			slot_align = I386_SLOT_ALIGN;
		}

		isel->slot_map[slot_number] = (int32_t)cg_slot_new(isel->out, slot_size, slot_align);

		/* The object's scope decides which other slots may share its bytes. */
		cg_slot_at(isel->out, (uint32_t)isel->slot_map[slot_number])->scope = ir_slot->scope;
	}

	/* Gives each register of the function its form. */
	for (register_number = 1;
	     register_number <= func->vreg_count;
	     register_number++) {
		type = ir_vreg_type(func, register_number);
		isel->fp_slot[register_number] = -1;

		/* A register in a pair has its halves already. */
		in_pair = cg_pair_is(&isel->pairs, register_number);
		if (in_pair)
			continue;

		/* A value the x87 works on waits in a slot of its own. */
		in_slot = i386_in_fp_slot(isel, type);
		if (in_slot) {
			isel->fp_slot[register_number] = (int32_t)cg_slot_new(isel->out, I386_FP_SLOT_SIZE, I386_WORD);
			continue;
		}

		/* Every other value that fits a word is one general register. */
		switch (type) {
		case IR_I8:
		case IR_I16:
		case IR_I32:
		case IR_F32:
			isel->vreg_map[register_number] = cg_vreg_new(isel->out, I386_CLASS_GPR);
			break;

		default:
			zc_internal_error(__FILE__, __LINE__, "register of a type i386 has no register for");
			break;
		}
	}
}

/* Lowers the entry: the hidden result pointer and the parameters from their places on the caller's stack. */
static void
i386_lower_entry(
	struct i386_isel *isel)
{
	const struct ir_func *func;
	const struct ir_param *param;
	const struct i386_arg_loc *loc;
	struct cg_operand source;
	struct cg_operand object;
	cg_reg rounded;
	unsigned count;
	unsigned number;
	unsigned word;

	func = isel->func;
	count = (unsigned)func->params.count;

	/* Lays out the parameters as a caller would have placed them. */
	i386_layout_params(isel->module, func, isel->arena, &isel->params);

	/* First what arrives in registers by regparm is moved out of them, before anything else can use them. */
	if (isel->params.hidden_in_register) {
		isel->hidden_return = i386_new_register(isel);
		i386_emit2(isel, I386_MOV, cg_opd_reg(isel->hidden_return, 4), cg_opd_reg(I386_EAX, 4));
	}

	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		loc = &isel->params.args[number];
		if (loc->reg_count == 0)
			continue;

		if (param->type == IR_BLK) {
			zc_error(isel->diag, NULL, "%s: an aggregate parameter of a function with the regparm attribute is not supported", isel->out->name);
			continue;
		}

		for (word = 0;
		     word < loc->reg_count;
		     word++)
			i386_move_word(isel, i386_result_word(isel, param->vreg, word), cg_opd_reg(i386_regparm_registers[loc->reg_index + word], 4));
	}

	/* A result in memory comes with its address as the first word of the arguments; keep it for the return. */
	if (isel->params.ret.by_hidden_pointer && !isel->params.hidden_in_register) {
		isel->hidden_return = i386_new_register(isel);
		source = cg_opd_mem(I386_EBP, CG_REG_NONE, 1, I386_ARGUMENT_OFFSET, 4);
		i386_emit2(isel, I386_MOV, cg_opd_reg(isel->hidden_return, 4), source);
	}

	/* Copies each parameter from its place on the caller's stack. */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		loc = &isel->params.args[number];
		if (loc->reg_count != 0)
			continue;
		source = cg_opd_mem(I386_EBP, CG_REG_NONE, 1, I386_ARGUMENT_OFFSET + (int64_t)loc->stack_offset, 4);

		/* An aggregate parameter is rebuilt in its slot; the caller's copy is not ours to keep. */
		if (param->type == IR_BLK) {
			if (i386_slot_overaligned(isel, param->slot)) {
				rounded = i386_new_register(isel);
				i386_round_slot_address(isel, param->slot, rounded);
				object = cg_opd_mem(rounded, CG_REG_NONE, 1, 0, 4);
			} else {
				object = cg_opd_slot((uint32_t)isel->slot_map[param->slot], 0, 4);
			}

			i386_copy_memory(isel, &object, &source, param->agg->size);
			continue;
		}

		/* A scalar is loaded into the registers or the slot its register lives in. */
		i386_load_value(isel, param->type, param->vreg, &source);
	}

	/* Goes on to the first IR block. */
	i386_emit1(isel, I386_JMP, cg_opd_block(isel->block_base));
}

/* Lowers one IR block. */
static void
i386_lower_block(
	struct i386_isel *isel,
	const struct ir_block *block)
{
	const struct ir_inst *inst;
	const struct ir_inst *next;
	uint32_t inst_count;
	uint32_t inst_number;
	int fused;

	/* The instructions of this block go to its machine block. */
	isel->current = i386_ir_block(isel, block->index);
	inst_count = ir_inst_count(block);

	/* Lowers the instructions in order; a comparison that fuses with the branch after it takes the branch with it. */
	for (inst_number = 0;
	     inst_number < inst_count;
	     inst_number++) {
		inst = ir_inst_at(block, inst_number);
		next = NULL;
		if (inst_number + 1 < inst_count)
			next = ir_inst_at(block, inst_number + 1);

		i386_lower_inst(isel, inst, next);

		fused = i386_branch_fused(isel, inst, next);
		if (fused)
			inst_number++;
	}
}

/*
 * Lowers one IR instruction, fusing it with the next one when they combine.
 *
 * A comparison fuses with the conditional branch after it when it is the
 * only user of the comparison's result; the lowering of the comparison then
 * writes the branch too, and the caller skips the branch.
 */
static void
i386_lower_inst(
	struct i386_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	const struct ir_inst *branch;
	struct cg_operand destination;
	struct cg_operand source;
	cg_reg result;
	int fused;

	/* Lowers the instruction by its operation. */
	switch (inst->op) {
	case IR_COPY:
		i386_lower_copy(isel, inst);
		break;

	case IR_CONST:
		i386_lower_constant(isel, inst);
		break;

	case IR_SLOTADDR:
		/* An address folded into its load or store makes no instruction. */
		if (isel->folded_address[inst->result] == NULL) {
			result = isel->vreg_map[inst->result];
			if (i386_slot_overaligned(isel, inst->slot))
				i386_round_slot_address(isel, inst->slot, result);
			else
				i386_emit2(isel, I386_LEA, cg_opd_reg(result, 4), cg_opd_slot((uint32_t)isel->slot_map[inst->slot], 0, 4));
		}
		break;

	case IR_GLOBALADDR:
		if (isel->folded_address[inst->result] == NULL) {
			result = isel->vreg_map[inst->result];
			i386_lower_global_address(isel, result, inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
		}
		break;

	case IR_ADD:
	case IR_SUB:
		if (inst->type == IR_I64)
			i386_pair_add(isel, inst);
		else
			i386_lower_binary(isel, inst);
		break;

	case IR_AND:
	case IR_OR:
	case IR_XOR:
		if (inst->type == IR_I64)
			i386_lower_pair_logic(isel, inst);
		else
			i386_lower_binary(isel, inst);
		break;

	case IR_MUL:
		i386_lower_multiply(isel, inst);
		break;

	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
		i386_lower_division(isel, inst);
		break;

	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
		i386_lower_shift(isel, inst);
		break;

	case IR_NEG:
	case IR_NOT:
		if (inst->type == IR_I64 && inst->op == IR_NEG)
			i386_pair_add(isel, inst);
		else if (inst->type == IR_I64)
			i386_lower_pair_logic(isel, inst);
		else
			i386_lower_unary(isel, inst);
		break;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_FNEG:
	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
	case IR_FPEXT:
	case IR_FPTRUNC:
		i386_lower_float(isel, inst, NULL);
		break;

	case IR_FCMP:
		branch = NULL;
		fused = i386_branch_fused(isel, inst, next);
		if (fused)
			branch = next;
		i386_lower_float(isel, inst, branch);
		break;

	case IR_ICMP:
		branch = NULL;
		fused = i386_branch_fused(isel, inst, next);
		if (fused)
			branch = next;
		i386_lower_icmp(isel, inst, branch);
		break;

	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
		i386_lower_int_conversion(isel, inst);
		break;

	case IR_LOAD:
		i386_lower_load(isel, inst);
		break;

	case IR_STORE:
		i386_lower_store(isel, inst);
		break;

	case IR_MEMCPY:
		i386_lower_memcpy(isel, inst);
		break;

	case IR_MEMSET:
		i386_lower_memset(isel, inst);
		break;

	case IR_ALLOCA:
		i386_lower_alloca(isel, inst);
		break;

	case IR_STACKSAVE:
		/* The position is the value of esp, which later allocations move down. */
		i386_emit2(isel, I386_MOV, cg_opd_reg(isel->vreg_map[inst->result], 4), cg_opd_reg(I386_ESP, 4));
		break;

	case IR_FRAMEADDR:
	case IR_RETADDR:
		zc_error(isel->diag, &inst->loc, "%s is not supported on this target",
			inst->op == IR_FRAMEADDR ? "__builtin_frame_address" : "__builtin_return_address");
		break;

	case IR_STACKRESTORE:
		/* The saved position is a register of the function (or a constant a test supplies). */
		source = i386_register_value(isel, &inst->a[0], IR_I32);
		i386_emit2(isel, I386_MOV, cg_opd_reg(I386_ESP, 4), source);
		isel->out->needs_frame_pointer = 1;
		break;

	case IR_CALL:
		i386_lower_call(isel, inst);
		break;

	case IR_VASTART:
		i386_lower_vastart(isel, inst);
		break;

	case IR_VAARG:
		i386_lower_vaarg(isel, inst);
		break;

	case IR_VACOPY:
		/* The two va_list objects are plain pointers. */
		destination = i386_address(isel, &inst->a[0], 0, 4);
		source = i386_address(isel, &inst->a[1], 0, 4);
		i386_copy_inline(isel, &destination, &source, I386_WORD);
		break;

	case IR_VAEND:
		/* The argument area needs no release. */
		break;

	case IR_BR:
	case IR_CBR:
	case IR_UNREACHABLE:
		i386_lower_branch(isel, inst);
		break;

	case IR_SWITCH:
		i386_lower_switch(isel, inst);
		break;

	case IR_RET:
		i386_lower_return(isel, inst);
		break;

	case IR_ATOMIC_LOAD:
		i386_lower_atomic_load(isel, inst);
		break;

	case IR_ATOMIC_STORE:
		i386_lower_atomic_store(isel, inst);
		break;

	case IR_ATOMIC_RMW:
		i386_lower_atomic_rmw(isel, inst);
		break;

	case IR_CMPXCHG:
		i386_lower_cmpxchg(isel, inst);
		break;

	case IR_FENCE:
		i386_lower_fence(isel, inst);
		break;

	case IR_ASM:
		i386_lower_asm(isel, inst);
		break;

	default:
		i386_lower_unsupported(isel, inst);
		break;
	}
}

/* Reports an operation this lowering has no form for. */
static void
i386_lower_unsupported(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	/* Names the operation and the function, so that the report says what to rewrite. */
	zc_error(isel->diag, &inst->loc, "%s: i386 has no lowering for the operation %s", isel->out->name, ir_op_name(inst->op));
}

/*
 * Returns the width in bytes of the integer an atomic operation works on.
 *
 * A width the module's features do not reach with the CPU's own instructions was made a call before this selection, so one that
 * arrives here is a broken invariant.  The 8 bytes of a 586 or later are the one case that is done by i386_lower_atomic8.
 */
static unsigned
i386_atomic_width(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	unsigned inline_max;
	unsigned size;

	/* The front end gives every atomic an integer type; a floating one travels as the integer of its size. */
	if (inst->type != IR_I8 && inst->type != IR_I16 && inst->type != IR_I32 && inst->type != IR_I64)
		zc_internal_error(__FILE__, __LINE__, "atomic of a type that is no integer reached the i386 selection");

	/* A width beyond what the features do in the CPU is a call by now. */
	size = (unsigned)ir_type_size(inst->type);
	inline_max = zc_target_atomic_inline_max(isel->module->target, isel->module->features);
	if (size > inline_max)
		zc_internal_error(__FILE__, __LINE__, "atomic wider than the target's inline width reached the i386 selection");

	/* Succeeded: 1, 2, 4 or 8. */
	return size;
}

/*
 * Returns the register an exchange or an add works in: the result register, or a new one when the result is also a register of the
 * address, which must stay until the memory has been reached.
 */
static cg_reg
i386_atomic_work_register(
	struct i386_isel *isel,
	const struct cg_operand *memory,
	cg_reg result)
{
	/* A result that is also the base or the index of the address cannot be written before the memory is reached. */
	if (memory->u.mem.base == result || memory->u.mem.index == result)
		return i386_new_register(isel);

	/* Succeeded: the result register itself. */
	return result;
}

/* Puts the value of a byte, a half or a word of memory into eax, zero-extended. */
static void
i386_atomic_load_accumulator(
	struct i386_isel *isel,
	const struct cg_operand *memory,
	unsigned size)
{
	struct cg_operand source;

	/* A whole word is a plain move; a byte or a half is zero-extended so that the register is not left with old bits. */
	source = i386_memory_at(memory, 0, size);
	if (size == I386_WORD)
		i386_emit2(isel, I386_MOV, cg_opd_reg(I386_EAX, 4), source);
	else
		i386_emit2(isel, I386_MOVZX, cg_opd_reg(I386_EAX, 4), source);
}

/*
 * Returns the kind an I386_ATOMIC8 takes for an 8-byte atomic instruction: 0 load, 1 store, 2 exchange (a sequentially consistent
 * store is an exchange whose old value is dropped), 3 add, 4 subtract, 5 and, 6 or, 7 xor and 8 compare and exchange.
 */
static unsigned
i386_atomic8_kind(
	const struct ir_inst *inst)
{
	/* Picks the kind by the instruction. */
	switch (inst->op) {
	case IR_ATOMIC_LOAD:
		return 0;

	case IR_ATOMIC_STORE:
		/* Only a store that is ordered with later loads has to be locked. */
		if (inst->order == IR_ORDER_SEQ_CST)
			return 2;

		return 1;

	case IR_CMPXCHG:
		return 8;

	default:
		break;
	}

	/* The read-modify-writes are numbered in the order of their operations, the exchange first. */
	switch (inst->rmw_op) {
	case IR_RMW_XCHG:
		return 2;

	case IR_RMW_ADD:
		return 3;

	case IR_RMW_SUB:
		return 4;

	case IR_RMW_AND:
		return 5;

	case IR_RMW_OR:
		return 6;

	default:
		break;
	}

	/* Succeeded: the one that is left. */
	return 7;
}

/* Writes the two words of an IR value into the 8-byte slot, the low one first. */
static void
i386_atomic8_put_value(
	struct i386_isel *isel,
	const struct cg_operand *slot,
	const struct ir_operand *value,
	enum ir_type type)
{
	unsigned word;

	/* Each word is a register, a half of a pair or a constant, and goes to the slot with one move. */
	for (word = 0;
	     word < 2;
	     word++)
		i386_emit2(isel, I386_MOV, i386_memory_at(slot, 4 * (int64_t)word, 4), i386_source_word(isel, value, type, word));
}

/*
 * Lowers an 8-byte atomic access of a 586 or later.
 *
 * CMPXCHG8B takes edx:eax, ecx:ebx and an address, which leaves no register of the four the allocator hands out for anything else,
 * so the access is one I386_ATOMIC8 that the text writer expands.  Everything the expansion reads is in frame slots: the object's
 * address (and the expected object's) is put in one, the value in another, and the old value is read from a third afterwards.
 *
 * Procedure referenced: [SDM2] Vol.2 CMPXCHG8B page; [SDM3] Vol.3A 8.1.1 "Guaranteed Atomic Operations".
 */
static void
i386_lower_atomic8(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand memory;
	struct cg_operand expected;
	struct cg_operand addresses;
	struct cg_operand value;
	struct cg_operand result;
	struct cg_inst *access;
	cg_reg address;
	unsigned kind;
	unsigned word;

	/* The kind says what the expansion does. */
	kind = i386_atomic8_kind(inst);

	/* The addresses wait in a slot: the object's first and, for a compare and exchange, the expected object's after it. */
	memory = i386_address(isel, &inst->a[0], 0, 8);
	address = i386_memory_address(isel, &memory);
	addresses = cg_opd_slot(cg_slot_new(isel->out, 8, I386_WORD), 0, 4);
	i386_emit2(isel, I386_MOV, addresses, cg_opd_reg(address, 4));
	if (kind == 8) {
		expected = i386_address(isel, &inst->a[1], 0, 8);
		address = i386_memory_address(isel, &expected);
		i386_emit2(isel, I386_MOV, i386_memory_at(&addresses, 4, 4), cg_opd_reg(address, 4));
	}

	/* The value to write, when the access has one, waits in a slot of its own. */
	value = cg_opd_none();
	if (kind != 0) {
		value = cg_opd_slot(cg_slot_new(isel->out, 8, I386_WORD), 0, 4);
		if (kind == 8)
			i386_atomic8_put_value(isel, &value, &inst->a[2], inst->type);
		else
			i386_atomic8_put_value(isel, &value, &inst->a[1], inst->type);
	}

	/* The result, when the access has one, is where the expansion leaves the old value. */
	result = cg_opd_none();
	if (inst->op != IR_ATOMIC_STORE)
		result = cg_opd_slot(cg_slot_new(isel->out, 8, I386_WORD), 0, 4);

	/* The load has no value and the store no result, so the operands are the kind, the addresses and the ones it has. */
	access = i386_append(isel, I386_ATOMIC8, 3);
	access->op[0] = cg_opd_imm(kind, 4);
	access->op[1] = addresses;
	if (kind == 0) {
		access->op[2] = result;
	} else if (inst->op == IR_ATOMIC_STORE) {
		access->op[2] = value;
	} else {
		access->operand_count = 4;
		access->op[2] = value;
		access->op[3] = result;
	}

	/* A store has no result to read back. */
	if (inst->op == IR_ATOMIC_STORE)
		return;

	/* A compare and exchange leaves 0 or 1 in the first word. */
	if (kind == 8) {
		i386_emit2(isel, I386_MOV, cg_opd_reg(isel->vreg_map[inst->result], 4), i386_memory_at(&result, 0, 4));
		return;
	}

	/* The old value is read back into the two registers of the result. */
	for (word = 0;
	     word < 2;
	     word++)
		i386_emit2(isel, I386_MOV, i386_result_word(isel, inst->result, word), i386_memory_at(&result, 4 * (int64_t)word, 4));
}

/*
 * Lowers an atomic load: every order is a plain load, because a load that is aligned is one access and loads are not reordered with
 * later loads and stores.
 *
 * Procedure referenced: [SDM3] Vol.3A 8.1.1 "Guaranteed Atomic Operations", 8.2.2 "Memory Ordering in P6 and More Recent Processor
 * Families".
 */
static void
i386_lower_atomic_load(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	unsigned size;

	/* Only the widths of the CPU's own instructions are selected; 8 bytes are an expansion of the text writer. */
	size = i386_atomic_width(isel, inst);
	if (size == 8) {
		i386_lower_atomic8(isel, inst);
		return;
	}

	/* The access is one load of the width of the type. */
	source = i386_address(isel, &inst->a[0], 0, size);
	i386_load_value(isel, inst->type, inst->result, &source);
}

/*
 * Lowers an atomic store: a plain store, and for seq_cst an exchange, which is locked and so is not reordered with later loads.
 * The byte of an exchange is in dl, the one byte register that is free here.
 *
 * Procedure referenced: [SDM2] Vol.2 XCHG page (a memory operand implies the lock); [SDM3] Vol.3A 8.1.2.2 "Software Controlled
 * Bus Locking", 8.2.2.
 */
static void
i386_lower_atomic_store(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand destination;
	cg_reg exchanged;
	unsigned size;

	/* Only the widths of the CPU's own instructions are selected; 8 bytes are an expansion of the text writer. */
	size = i386_atomic_width(isel, inst);
	if (size == 8) {
		i386_lower_atomic8(isel, inst);
		return;
	}

	destination = i386_address(isel, &inst->a[0], 0, size);

	/* A store that need not be ordered with later loads is a plain store. */
	if (inst->order != IR_ORDER_SEQ_CST) {
		i386_store_value(isel, inst->type, &destination, &inst->a[1]);
		return;
	}

	/* A sequentially consistent store exchanges the value into memory; the old value is dropped. */
	if (size == 1)
		exchanged = I386_EDX;
	else
		exchanged = i386_new_register(isel);

	i386_put_operand(isel, exchanged, i386_value(isel, &inst->a[1], inst->type));
	i386_emit2(isel, I386_XCHG, cg_opd_reg(exchanged, size), destination);
}

/*
 * Lowers an atomic read-modify-write.
 *
 * Exchange, add and subtract are one locked instruction on a register that holds the operand and takes the old value.  And, or and
 * xor are one locked instruction on memory when nobody reads the old value; otherwise they are a loop of compare-and-exchange on a
 * word-wide copy of the old value, so that only the compare-and-exchange needs a byte register.
 *
 * Procedure referenced: [SDM2] Vol.2 XCHG, XADD, CMPXCHG and LOCK pages; [SDM3] Vol.3A 8.1.2 "Bus Locking".
 */
static void
i386_lower_atomic_rmw(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand memory;
	struct cg_operand value;
	cg_reg old_value;
	cg_reg work;
	cg_reg attempt;
	uint32_t loop_block;
	uint32_t done_block;
	uint32_t opcode;
	unsigned size;

	/* Only the widths of the CPU's own instructions are selected; 8 bytes are an expansion of the text writer. */
	size = i386_atomic_width(isel, inst);
	if (size == 8) {
		i386_lower_atomic8(isel, inst);
		return;
	}

	old_value = isel->vreg_map[inst->result];
	memory = i386_address(isel, &inst->a[0], 0, size);

	/* Exchange, add and subtract put the operand in a register and swap it with or add it to memory. */
	if (inst->rmw_op == IR_RMW_XCHG || inst->rmw_op == IR_RMW_ADD || inst->rmw_op == IR_RMW_SUB) {
		if (size == 1)
			work = I386_EDX;
		else
			work = i386_atomic_work_register(isel, &memory, old_value);

		i386_put_operand(isel, work, i386_value(isel, &inst->a[1], inst->type));

		/* A subtraction adds the negated operand. */
		if (inst->rmw_op == IR_RMW_SUB)
			i386_emit1(isel, I386_NEG, cg_opd_reg(work, 4));

		if (inst->rmw_op == IR_RMW_XCHG)
			i386_emit2(isel, I386_XCHG, cg_opd_reg(work, size), memory);
		else
			i386_emit2(isel, I386_LOCK_XADD, cg_opd_reg(work, size), memory);

		/* The old value is in the work register. */
		if (work != old_value)
			i386_emit2(isel, I386_MOV, cg_opd_reg(old_value, 4), cg_opd_reg(work, 4));

		return;
	}

	/* The bit operations pick their instruction. */
	if (inst->rmw_op == IR_RMW_AND)
		opcode = I386_AND;
	else if (inst->rmw_op == IR_RMW_OR)
		opcode = I386_OR;
	else
		opcode = I386_XOR;

	/* Nobody reads the old value: one locked instruction on memory. */
	if (isel->use_count[inst->result] == 0) {
		value = i386_value(isel, &inst->a[1], inst->type);
		if (value.kind == CG_OPD_IMM) {
			value = cg_opd_imm(i386_sign_extend((uint64_t)value.u.imm, size), size);
		} else if (size == 1) {
			i386_put_operand(isel, I386_EDX, value);
			value = cg_opd_reg(I386_EDX, 1);
		} else {
			value.size = size;
		}

		i386_emit3(isel, I386_LOCK_ARITH, memory, value, cg_opd_imm(opcode, 4));
		return;
	}

	/* The old value is read: try the new value against the last value seen until memory still holds it. */
	loop_block = i386_new_block(isel);
	done_block = i386_new_block(isel);
	i386_atomic_load_accumulator(isel, &memory, size);
	i386_emit1(isel, I386_JMP, cg_opd_block(loop_block));
	isel->current = loop_block;
	if (size == 1)
		attempt = I386_EDX;
	else
		attempt = i386_new_register(isel);

	i386_emit2(isel, I386_MOV, cg_opd_reg(attempt, 4), cg_opd_reg(I386_EAX, 4));
	i386_emit2(isel, opcode, cg_opd_reg(attempt, 4), i386_value(isel, &inst->a[1], inst->type));
	i386_emit3(isel, I386_LOCK_CMPXCHG, cg_opd_reg(I386_EAX, size), cg_opd_reg(attempt, size), memory);
	i386_emit2(isel, I386_JCC, cg_opd_imm(I386_CC_NE, 4), cg_opd_block(loop_block));
	i386_emit1(isel, I386_JMP, cg_opd_block(done_block));
	isel->current = done_block;
	i386_emit2(isel, I386_MOV, cg_opd_reg(old_value, 4), cg_opd_reg(I386_EAX, 4));
}

/*
 * Lowers a compare-and-exchange.
 *
 * The expected value is read into eax; a locked compare-and-exchange stores the desired value when memory holds it, and otherwise
 * leaves the value it found in eax, which is written back to the expected object.  The result is a constant of each of the two
 * blocks: a flag made by SETcc would be a write to al, which is the register that holds the value to write back.
 *
 * Procedure referenced: [SDM2] Vol.2 CMPXCHG page (eax is compared with the destination; ZF is set and the source stored when they
 * are equal, ZF is cleared and the destination loaded into eax when not).
 */
static void
i386_lower_cmpxchg(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand object;
	struct cg_operand expected;
	struct cg_operand desired;
	cg_reg result;
	uint32_t failed_block;
	uint32_t succeeded_block;
	uint32_t done_block;
	unsigned size;

	/* Only the widths of the CPU's own instructions are selected; 8 bytes are an expansion of the text writer. */
	size = i386_atomic_width(isel, inst);
	if (size == 8) {
		i386_lower_atomic8(isel, inst);
		return;
	}

	result = isel->vreg_map[inst->result];
	object = i386_address(isel, &inst->a[0], 0, size);
	expected = i386_address(isel, &inst->a[1], 0, size);
	failed_block = i386_new_block(isel);
	succeeded_block = i386_new_block(isel);
	done_block = i386_new_block(isel);

	/* The new value is in a register of the width; a byte of it is in dl. */
	desired = cg_opd_reg(I386_EDX, 1);
	if (size != 1) {
		desired = i386_register_value(isel, &inst->a[2], inst->type);
		desired.size = size;
	}

	i386_atomic_load_accumulator(isel, &expected, size);
	if (size == 1)
		i386_put_operand(isel, I386_EDX, i386_value(isel, &inst->a[2], inst->type));

	i386_emit3(isel, I386_LOCK_CMPXCHG, cg_opd_reg(I386_EAX, size), desired, object);
	i386_emit2(isel, I386_JCC, cg_opd_imm(I386_CC_E, 4), cg_opd_block(succeeded_block));
	i386_emit1(isel, I386_JMP, cg_opd_block(failed_block));

	/* A failed exchange tells the caller what memory held. */
	isel->current = failed_block;
	i386_emit2(isel, I386_MOV, expected, cg_opd_reg(I386_EAX, size));
	i386_move_constant(isel, result, 0);
	i386_emit1(isel, I386_JMP, cg_opd_block(done_block));

	/* A successful one is a 1. */
	isel->current = succeeded_block;
	i386_move_constant(isel, result, 1);
	i386_emit1(isel, I386_JMP, cg_opd_block(done_block));

	/* The code after the exchange goes on in the block both reach. */
	isel->current = done_block;
}

/*
 * Lowers a fence: only a sequentially consistent thread fence is an instruction, a locked OR of zero into the top of the stack,
 * which is not reordered with the loads and stores before and after it and exists on every CPU of the target (MFENCE needs SSE2).
 * A signal fence and the weaker orders only order the compiler, and the code is written in the IR order.
 *
 * Procedure referenced: [SDM3] Vol.3A 8.2.2 (locked instructions have a total order, and loads and stores are not reordered with
 * locked instructions), 8.1.2.2.
 */
static void
i386_lower_fence(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	/* A signal fence and every weaker order need no instruction. */
	if ((inst->flags & IR_FLAG_SIGNAL_FENCE) != 0 || inst->order != IR_ORDER_SEQ_CST)
		return;

	i386_emit3(isel, I386_LOCK_ARITH, cg_opd_mem(I386_ESP, CG_REG_NONE, 1, 0, 4), cg_opd_imm(0, 4), cg_opd_imm(I386_OR, 4));
}

/*
 * Tells whether a comparison and the conditional branch after it become one
 * compare and jump: the branch tests nothing but the comparison's result,
 * and that result has no other use.
 */
static int
i386_branch_fused(
	const struct i386_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	/* Only a comparison fuses, and only with the branch right after it. */
	if (next == NULL)
		return 0;

	if (inst->op != IR_ICMP && inst->op != IR_FCMP)
		return 0;

	if (next->op != IR_CBR)
		return 0;

	/* The branch must read exactly the comparison's result. */
	if (inst->result == 0)
		return 0;

	if (next->a[0].kind != IR_OPD_VREG)
		return 0;

	if (next->a[0].u.vreg != inst->result)
		return 0;

	/* Nothing else may read the result, since no register holds it. */
	if (isel->use_count[inst->result] != 1)
		return 0;

	/* Succeeded: one compare and jump. */
	return 1;
}

/* Returns a new virtual register of the general class. */
static cg_reg
i386_new_register(
	struct i386_isel *isel)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, I386_CLASS_GPR);

	/* Succeeded: the new register. */
	return reg;
}

/* Appends an instruction to the block being lowered. */
static struct cg_inst *
i386_append(
	struct i386_isel *isel,
	uint32_t opcode,
	unsigned operand_count)
{
	struct cg_block *block;
	struct cg_inst *inst;

	/* Finds the machine block and adds the empty instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	inst = cg_append(block, opcode, operand_count, NULL);

	/* Succeeded: the instruction, whose operands the caller fills. */
	return inst;
}

/* Appends an instruction of no operand. */
static void
i386_emit0(
	struct i386_isel *isel,
	uint32_t opcode)
{
	/* The instruction has nothing to fill. */
	i386_append(isel, opcode, 0);
}

/* Appends an instruction of one operand. */
static void
i386_emit1(
	struct i386_isel *isel,
	uint32_t opcode,
	struct cg_operand first)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operand. */
	inst = i386_append(isel, opcode, 1);
	inst->op[0] = first;
}

/* Appends an instruction of two operands. */
static void
i386_emit2(
	struct i386_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = i386_append(isel, opcode, 2);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Appends an instruction of three operands. */
static void
i386_emit3(
	struct i386_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = i386_append(isel, opcode, 3);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Appends an empty machine block and returns its number. */
static uint32_t
i386_new_block(
	struct i386_isel *isel)
{
	struct cg_block *block;

	/* Asks the function for the block. */
	block = cg_block_new(isel->out);

	/* Succeeded: the number of the new block. */
	return block->index;
}

/* Returns the machine block of an IR block. */
static uint32_t
i386_ir_block(
	const struct i386_isel *isel,
	uint32_t block)
{
	/* The entry block comes first, so every IR block moves up by the base. */
	return block + isel->block_base;
}

/* Extends the low size bytes of value to a signed 64-bit value. */
static int64_t
i386_sign_extend(
	uint64_t value,
	unsigned size)
{
	uint64_t mask;
	uint64_t sign;
	unsigned bits;

	/* A full-width value is its own signed form. */
	if (size >= 8)
		return (int64_t)value;

	/* Keeps the low bits and extends the top one of them. */
	bits = size * 8;
	mask = ((uint64_t)1 << bits) - 1;
	sign = (uint64_t)1 << (bits - 1);
	value &= mask;
	if ((value & sign) != 0)
		return -(int64_t)((mask + 1) - value);

	/* Succeeded: the value is non-negative in its width. */
	return (int64_t)value;
}

/*
 * Returns word number word (0 is the low one) of a constant of a type as a
 * signed 32-bit value: a narrow constant is extended, a 64-bit one is cut in
 * two.
 */
static int64_t
i386_constant_word(
	uint64_t bits,
	enum ir_type type,
	unsigned word)
{
	unsigned size;

	size = ir_type_size(type);

	/* A value that fits one word is its sign extension, whichever its type. */
	if (size < 8)
		return i386_sign_extend(bits, size);

	/* The two halves of a 64-bit value are the two words. */
	if (word == 0)
		return i386_sign_extend(bits & 0xffffffffU, 4);

	return i386_sign_extend((bits >> 32) & 0xffffffffU, 4);
}

/* Moves a constant into a register; the move leaves the flags alone, so it may sit inside a carry chain. */
static void
i386_move_constant(
	struct i386_isel *isel,
	cg_reg dst,
	int64_t value)
{
	/* A constant is one immediate move, zero included. */
	i386_emit2(isel, I386_MOV, cg_opd_reg(dst, 4), cg_opd_imm(value, 4));
}

/* Returns the MIR operand of an IR value that fits one word: a register or an immediate. */
static struct cg_operand
i386_value(
	struct i386_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	struct cg_operand value;
	cg_reg reg;

	/* Takes the value by what the operand is. */
	switch (operand->kind) {
	case IR_OPD_VREG:
		/* A register of the function. */
		reg = isel->vreg_map[operand->u.vreg];
		if (reg == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "value of a type that has no single register");
		value = cg_opd_reg(reg, 4);
		break;

	case IR_OPD_IMM:
		/* A constant is its low bits, as a signed value of the width. */
		value = cg_opd_imm(i386_constant_word(operand->u.imm, type, 0), 4);
		break;

	case IR_OPD_GLOBAL:
		/* The address of a symbol is made in a register. */
		reg = i386_new_register(isel);
		i386_lower_global_address(isel, reg, operand->u.global.symbol, operand->u.global.offset);
		value = cg_opd_reg(reg, 4);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that is no value");
		value = cg_opd_none();
		break;
	}

	/* Succeeded: the value. */
	return value;
}

/* Returns an IR value of one word as a register operand, moving a constant into one. */
static struct cg_operand
i386_register_value(
	struct i386_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	struct cg_operand value;
	cg_reg temporary;

	/* Takes the value; a register is already what is wanted. */
	value = i386_value(isel, operand, type);
	if (value.kind != CG_OPD_IMM)
		return value;

	/* A constant is moved into a new register. */
	temporary = i386_new_register(isel);
	i386_move_constant(isel, temporary, value.u.imm);

	/* Succeeded: the register that holds the constant. */
	return cg_opd_reg(temporary, 4);
}

/* Returns word number word of the storage of an IR register: its register, a half of its pair or a word of its slot. */
static struct cg_operand
i386_result_word(
	const struct i386_isel *isel,
	ir_vreg vreg,
	unsigned word)
{
	struct cg_pair pair;
	int in_pair;

	/* A register that is one word is its machine register. */
	if (isel->vreg_map[vreg] != CG_REG_NONE)
		return cg_opd_reg(isel->vreg_map[vreg], 4);

	/* A 64-bit value is its two halves, the low one first. */
	in_pair = cg_pair_is(&isel->pairs, vreg);
	if (in_pair) {
		pair = cg_pair_of(&isel->pairs, vreg);
		if (word == 0)
			return cg_opd_reg(pair.low, 4);

		return cg_opd_reg(pair.high, 4);
	}

	/* Anything else is a hardware-floating value in its slot. */
	if (isel->fp_slot[vreg] < 0)
		zc_internal_error(__FILE__, __LINE__, "register that has no storage");

	return cg_opd_slot((uint32_t)isel->fp_slot[vreg], 4 * (int64_t)word, 4);
}

/* Returns word number word of an IR value as a register, an immediate or a word of memory. */
static struct cg_operand
i386_source_word(
	struct i386_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type,
	unsigned word)
{
	struct cg_operand value;

	/* A register is its storage. */
	if (operand->kind == IR_OPD_VREG) {
		value = i386_result_word(isel, operand->u.vreg, word);
		return value;
	}

	/* A constant is cut in words; a symbol's address is made in a register. */
	if (operand->kind == IR_OPD_IMM) {
		value = cg_opd_imm(i386_constant_word(operand->u.imm, type, word), 4);
		return value;
	}

	value = i386_value(isel, operand, type);

	/* Succeeded: the address of the symbol. */
	return value;
}

/*
 * Moves one word between a register, an immediate and memory.  Two memory
 * words, and a symbol's address stored to memory, go through a new register.
 * The moves leave the flags alone.
 */
static void
i386_move_word(
	struct i386_isel *isel,
	struct cg_operand dst,
	struct cg_operand src)
{
	cg_reg temporary;

	/* A move of a register onto itself is nothing. */
	if (dst.kind == CG_OPD_REG && src.kind == CG_OPD_REG && dst.u.reg == src.u.reg)
		return;

	/* The machine moves memory to memory only through a register. */
	if (dst.kind == CG_OPD_MEM && src.kind == CG_OPD_MEM) {
		temporary = i386_new_register(isel);
		i386_emit2(isel, I386_MOV, cg_opd_reg(temporary, 4), src);
		i386_emit2(isel, I386_MOV, dst, cg_opd_reg(temporary, 4));
		return;
	}

	/* Any other pair of kinds is one move. */
	i386_emit2(isel, I386_MOV, dst, src);
}

/*
 * Widens a value of a narrow integer type to 32 bits in a new register, by
 * sign or zero extension.
 */
static cg_reg
i386_widen(
	struct i386_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type,
	int is_signed)
{
	struct cg_operand value;
	cg_reg wide;
	unsigned size;
	uint64_t constant;

	size = ir_type_size(type);
	wide = i386_new_register(isel);

	/* A constant is extended here, and moved in as a 32-bit constant. */
	if (operand->kind == IR_OPD_IMM) {
		constant = operand->u.imm;
		if (is_signed) {
			i386_move_constant(isel, wide, i386_sign_extend(constant, size));
		} else {
			constant &= ((uint64_t)1 << (size * 8)) - 1;
			i386_move_constant(isel, wide, i386_sign_extend(constant, 4));
		}

		return wide;
	}

	/* A register is extended by the instructions that do not need a byte register. */
	value = i386_value(isel, operand, type);
	if (is_signed && size == 2) {
		i386_emit2(isel, I386_MOVSX, cg_opd_reg(wide, 4), cg_opd_reg(value.u.reg, 2));
	} else if (is_signed) {
		i386_emit2(isel, I386_MOV, cg_opd_reg(wide, 4), value);
		i386_emit2(isel, I386_SHL, cg_opd_reg(wide, 4), cg_opd_imm((int64_t)(32 - size * 8), 1));
		i386_emit2(isel, I386_SAR, cg_opd_reg(wide, 4), cg_opd_imm((int64_t)(32 - size * 8), 1));
	} else {
		i386_emit2(isel, I386_MOV, cg_opd_reg(wide, 4), value);
		i386_emit2(isel, I386_AND, cg_opd_reg(wide, 4), cg_opd_imm((int64_t)(((uint64_t)1 << (size * 8)) - 1), 4));
	}

	/* Succeeded: the 32-bit register. */
	return wide;
}

/* Returns a memory operand moved by extra bytes and accessing size bytes. */
static struct cg_operand
i386_memory_at(
	const struct cg_operand *memory,
	int64_t extra,
	unsigned size)
{
	struct cg_operand moved;

	/* Copies the operand and moves the displacement. */
	moved = *memory;
	moved.u.mem.disp += extra;
	moved.size = size;

	/* Succeeded: the moved operand. */
	return moved;
}

/* Returns a register that holds the address of a memory operand. */
static cg_reg
i386_memory_address(
	struct i386_isel *isel,
	const struct cg_operand *memory)
{
	cg_reg reg;

	/* A plain register base needs no computation. */
	if (memory->u.mem.slot < 0 &&
	    memory->u.mem.symbol == 0 &&
	    memory->u.mem.index == CG_REG_NONE &&
	    memory->u.mem.disp == 0 &&
	    memory->u.mem.base != CG_REG_NONE)
		return memory->u.mem.base;

	/* Any other address is computed by lea. */
	reg = i386_new_register(isel);
	i386_emit2(isel, I386_LEA, cg_opd_reg(reg, 4), i386_memory_at(memory, 0, 4));

	/* Succeeded: the register that holds the address. */
	return reg;
}

/* Returns the MIR memory operand of base plus offset. */
static struct cg_operand
i386_address(
	struct i386_isel *isel,
	const struct ir_operand *base,
	int64_t offset,
	unsigned size)
{
	struct cg_operand result;
	const struct ir_inst *definition;
	const struct ir_symbol *symbol;
	cg_reg base_reg;
	int64_t displacement;

	base_reg = CG_REG_NONE;

	/* An offset past 32 bits wraps, as every address of this machine does. */
	displacement = i386_sign_extend((uint64_t)offset & 0xffffffffU, 4);

	/* Finds the register or the symbol the address is made of. */
	switch (base->kind) {
	case IR_OPD_GLOBAL:
		/* A symbol's address is a constant of the link, so the access names it directly; code that moves reaches it from the table, or through its slot. */
		symbol = ir_symbol_at(isel->module, base->u.global.symbol);
		if (!symbol->thread_local) {
			result = i386_symbol_memory(isel, base->u.global.symbol, base->u.global.offset + displacement, size);
			return result;
		}

		/* A thread-local symbol's address is made by its own sequence, which leaves the address in a register. */
		base_reg = i386_new_register(isel);
		i386_lower_global_address(isel, base_reg, base->u.global.symbol, base->u.global.offset);
		break;

	case IR_OPD_VREG:
		/* The address of a slot or of a symbol that was folded names its target directly. */
		definition = isel->folded_address[base->u.vreg];
		if (definition != NULL) {
			if (definition->op == IR_SLOTADDR) {
				result = cg_opd_slot((uint32_t)isel->slot_map[definition->slot], displacement, size);
				return result;
			}

			result = i386_symbol_memory(isel, definition->a[0].u.global.symbol, definition->a[0].u.global.offset + displacement, size);
			return result;
		}

		base_reg = isel->vreg_map[base->u.vreg];
		break;

	case IR_OPD_IMM:
		/* A constant address is put in a register. */
		base_reg = i386_new_register(isel);
		i386_move_constant(isel, base_reg, i386_sign_extend(base->u.imm & 0xffffffffU, 4));
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that is no address");
		break;
	}

	/* Succeeded: the memory at the sum. */
	result = cg_opd_mem(base_reg, CG_REG_NONE, 1, displacement, size);
	return result;
}

/* Lowers the address of a symbol: the symbol's own address as a constant of the link, or in position-independent code from the table. */
static void
i386_lower_global_address(
	struct i386_isel *isel,
	cg_reg result,
	uint32_t symbol,
	int64_t offset)
{
	const struct ir_symbol *definition;
	struct cg_operand slot;

	/* A thread-local symbol is reached through the thread pointer. */
	definition = ir_symbol_at(isel->module, symbol);
	if (definition->thread_local) {
		i386_lower_tls_address(isel, result, symbol, offset);
		return;
	}

	/* In position-independent code a symbol bound here is a distance from the table, and any other is read from its slot of the table. */
	if (isel->pic) {
		if (i386_symbol_is_local(isel->module, symbol)) {
			i386_emit2(isel, I386_LEA, cg_opd_reg(result, 4), i386_symbol_memory(isel, symbol, offset, 4));
			return;
		}

		slot = cg_opd_symmem(symbol + 1, 0, CG_REF_GOT, 4);
		slot.u.mem.base = I386_EBX;
		i386_emit2(isel, I386_MOV, cg_opd_reg(result, 4), slot);
		if (offset != 0)
			i386_emit2(isel, I386_ADD, cg_opd_reg(result, 4), cg_opd_imm(i386_sign_extend((uint64_t)offset & 0xffffffffU, 4), 4));
		return;
	}

	/* Any other symbol's address is an immediate the linker fills. */
	i386_emit2(isel, I386_MOV, cg_opd_reg(result, 4), cg_opd_sym(symbol + 1, offset, CG_REF_PCREL));
}

/*
 * Lowers the address of a thread-local symbol plus an offset into a register.
 *
 * The thread pointer is the first word at %gs:0, which holds its own address (variant II: the thread-local blocks are
 * below it, so an offset from it is negative).  A module that may go into a shared object cannot know where its blocks
 * are (general-dynamic: leal sym@tlsgd(,%ebx,1), %eax, which puts in eax the address of the symbol's pair of words in
 * the global offset table, then call ___tls_get_addr@PLT, which returns the symbol's address in eax; the offset into the
 * object is added after it).  The call destroys the caller-saved registers like any call, and the function that goes
 * through the PLT needs ebx to hold the table's start.  Otherwise a symbol defined here has a constant offset from the
 * thread pointer (local-exec: leal sym@ntpoff+off(%r), %r); any other symbol of an executable has its offset in a word
 * the linker knows by the symbol's name, which is read with an absolute address (initial-exec: movl sym@indntpoff, %t,
 * then addl %t, %r).
 *
 * Values referenced: [TLS] 4.1 (IA-32 general-dynamic: leal x@tlsgd(,%ebx,1), %eax; call ___tls_get_addr@PLT), 4.3 (IA-32
 * local-exec and initial-exec, and the @ntpoff and @indntpoff expressions); [I386ABI] 3.3.1 Table 3.6 (R_386_TLS_GD,
 * R_386_TLS_LE, R_386_TLS_IE).
 */
static void
i386_lower_tls_address(
	struct i386_isel *isel,
	cg_reg result,
	uint32_t symbol,
	int64_t offset)
{
	const struct ir_symbol *definition;
	struct cg_operand thread_pointer;
	struct cg_operand place;
	struct cg_inst *call;
	cg_reg slot_value;
	int64_t displacement;

	displacement = i386_sign_extend((uint64_t)offset & 0xffffffffU, 4);

	/* General-dynamic: the call finds the address in eax, and the offset is added after it. */
	if (isel->module->may_be_shared) {
		/* The pair of words is named from ebx, which only position-independent code keeps. */
		if (!isel->pic) {
			zc_error(isel->diag, NULL, "%s: i386 general-dynamic thread-local access needs position-independent code", isel->out->name);
			return;
		}

		/* The index is ebx with no base, which is how the pair of the symbol is named from the table's start. */
		place = cg_opd_symmem(symbol + 1, 0, CG_REF_TLS_GD, 4);
		place.u.mem.index = I386_EBX;
		i386_emit2(isel, I386_LEA, cg_opd_reg(I386_EAX, 4), place);

		/* The function is named by no symbol of the module: a memory operand of no symbol and the general-dynamic kind stands for it. */
		call = i386_append(isel, I386_CALL, 2);
		call->op[0] = cg_opd_mem(CG_REG_NONE, CG_REG_NONE, 1, 0, 4);
		call->op[0].u.mem.ref = CG_REF_TLS_GD;
		call->op[1] = cg_opd_imm(0, 4);
		isel->out->has_calls = 1;

		i386_emit2(isel, I386_MOV, cg_opd_reg(result, 4), cg_opd_reg(I386_EAX, 4));
		if (displacement != 0)
			i386_emit2(isel, I386_ADD, cg_opd_reg(result, 4), cg_opd_imm(displacement, 4));

		return;
	}

	definition = ir_symbol_at(isel->module, symbol);

	/* The thread pointer: a memory operand that is the word at %gs:0, which is how the machine keeps a base the registers cannot hold. */
	thread_pointer = cg_opd_mem(CG_REG_NONE, CG_REG_NONE, 1, 0, 4);
	thread_pointer.u.mem.ref = CG_REF_TLS_LE;

	/* Local-exec: the symbol is in this executable, so its offset from the thread pointer is a constant of the link. */
	if (definition->defined) {
		i386_emit2(isel, I386_MOV, cg_opd_reg(result, 4), thread_pointer);
		place = cg_opd_symmem(symbol + 1, displacement, CG_REF_TLS_LE, 4);
		place.u.mem.base = result;
		i386_emit2(isel, I386_LEA, cg_opd_reg(result, 4), place);
		return;
	}

	/* Initial-exec: the offset is read from a word of the linker's by an absolute address, and added to the thread pointer. */
	slot_value = i386_new_register(isel);
	i386_emit2(isel, I386_MOV, cg_opd_reg(slot_value, 4), cg_opd_symmem(symbol + 1, 0, CG_REF_TLS_IE, 4));
	i386_emit2(isel, I386_MOV, cg_opd_reg(result, 4), thread_pointer);
	i386_emit2(isel, I386_ADD, cg_opd_reg(result, 4), cg_opd_reg(slot_value, 4));
	if (displacement != 0)
		i386_emit2(isel, I386_ADD, cg_opd_reg(result, 4), cg_opd_imm(displacement, 4));
}

/*
 * Tells whether an operand is the target of the call that finds a thread-local block.
 *
 * The function is ___tls_get_addr, which no symbol of the module stands for (the module does not list it, and an operand
 * that names a symbol of number zero is refused by the machine-code checks).  So, as the thread pointer at %gs:0 is a
 * memory operand of no symbol and the local-exec kind, the target is a memory operand of no symbol, no register and the
 * general-dynamic kind; the emitter writes it as ___tls_get_addr@PLT.  The call takes the address of the symbol's pair
 * of words in eax (the lea before it, whose memory operand names the symbol, has ebx as its index and no base, and is
 * written symbol@TLSGD(,%ebx,1)), and the assembler makes the two relocations R_386_TLS_GD and, 5 bytes on, R_386_PLT32
 * against the undefined ___tls_get_addr, in that order, which the linker's rewriting of the sequence needs.
 */
static int
i386_is_tls_call_target(
	const struct cg_operand *operand)
{
	if (operand->kind != CG_OPD_MEM)
		return 0;

	if (operand->u.mem.symbol != 0 || operand->u.mem.slot >= 0)
		return 0;

	if (operand->u.mem.ref != CG_REF_TLS_GD)
		return 0;

	return 1;
}

/*
 * Returns the memory operand of size bytes at a symbol plus an offset.
 *
 * Code that is not position independent names the symbol's address.  In position-independent code a symbol bound here is
 * at its distance from the table whose start ebx holds: a symbol operand with ebx as its base and the direct kind of
 * reference, which the assembler turns into @GOTOFF.  Any other symbol's address is in its slot of the table, so the
 * address is loaded into a register first and the operand is based on that.
 */
static struct cg_operand
i386_symbol_memory(
	struct i386_isel *isel,
	uint32_t symbol,
	int64_t offset,
	unsigned size)
{
	struct cg_operand result;
	cg_reg base;

	/* A symbol of code that does not move is named by its address. */
	if (!isel->pic) {
		result = cg_opd_symmem(symbol + 1, offset, CG_REF_PCREL, size);
		return result;
	}

	/* A symbol bound here is a distance from the table. */
	if (i386_symbol_is_local(isel->module, symbol)) {
		result = cg_opd_symmem(symbol + 1, offset, CG_REF_PCREL, size);
		result.u.mem.base = I386_EBX;
		return result;
	}

	/* Any other symbol's address is read from its slot first. */
	base = i386_new_register(isel);
	i386_lower_global_address(isel, base, symbol, 0);
	result = cg_opd_mem(base, CG_REG_NONE, 1, offset, size);
	return result;
}

/* Tells whether an operand needs the table's pointer in ebx: a memory operand that has ebx for its base, or a call through the PLT. */
static int
i386_operand_needs_got(
	const struct cg_operand *operand)
{
	/* A memory operand based on ebx (a distance from the table, or a slot of it), or indexed by it (a general-dynamic pair). */
	if (operand->kind == CG_OPD_MEM && (operand->u.mem.base == I386_EBX || operand->u.mem.index == I386_EBX))
		return 1;

	/* A call through the PLT needs ebx to hold the table's start. */
	if (operand->kind == CG_OPD_SYM && operand->u.sym.ref == CG_REF_CALL)
		return 1;

	/* So does the call that finds a thread-local block, which goes through the PLT. */
	if (i386_is_tls_call_target(operand))
		return 1;

	/* Nothing else does. */
	return 0;
}

/* Puts the instruction that makes the table's pointer at the start of a function that uses it. */
static void
i386_insert_got_base(
	struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	struct cg_inst *got;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;
	int needed;

	/* Looks at every operand of every instruction. */
	needed = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func) && !needed;
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block) && !needed;
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				if (i386_operand_needs_got(&inst->op[position]))
					needed = 1;
			}
		}
	}

	/* A function that never touches the table does not set it up. */
	if (!needed)
		return;

	/* The first instruction of the entry block puts the table's start in ebx. */
	got = cg_insert(cg_block_at(func, 0), 0, I386_GOT_BASE, 1, NULL);
	got->op[0] = cg_opd_reg(I386_EBX, 4);
}

/*
 * Tells whether a symbol is bound in this module.
 *
 * Such a symbol cannot be replaced by another module's definition, so a call
 * to it needs no PLT entry in position-independent code.  A non-weak undefined
 * symbol with hidden or internal visibility must be defined in the same linked
 * output, so it needs no GOT slot either.
 */
static int
i386_symbol_is_local(
	const struct ir_module *module,
	uint32_t symbol)
{
	const struct ir_symbol *definition;

	definition = ir_symbol_at(module, symbol);

	/* An undefined symbol is bound here only when it is non-weak and hidden or internal. */
	if (!definition->defined) {
		if (definition->weak)
			return 0;
		if (definition->visibility == ZC_STV_HIDDEN || definition->visibility == ZC_STV_INTERNAL)
			return 1;
		return 0;
	}

	/* A static definition and a definition that is not exported cannot be interposed. */
	if (definition->linkage == IR_LINK_INTERNAL)
		return 1;

	if (definition->visibility == ZC_STV_HIDDEN)
		return 1;

	if (definition->visibility == ZC_STV_PROTECTED)
		return 1;

	if (definition->visibility == ZC_STV_INTERNAL)
		return 1;

	/* Succeeded: an exported definition may be replaced at run time. */
	return 0;
}

/* Returns the call target operand of a symbol: a direct call when it is bound here, through the PLT in position-independent code otherwise. */
static struct cg_operand
i386_call_target(
	struct i386_isel *isel,
	uint32_t symbol)
{
	struct cg_operand target;
	int local;

	/*
	 * A symbol bound in this module is called directly, and so is every symbol in code that is not position independent:
	 * that code does not put the table's start in ebx, which a PLT entry of a position-independent output jumps through, so
	 * the call is R_386_PC32 and a link that would need such an entry refuses it instead of making a call that goes astray.
	 */
	local = i386_symbol_is_local(isel->module, symbol);
	if (local || !isel->pic)
		target = cg_opd_sym(symbol + 1, 0, CG_REF_PCREL);
	else
		target = cg_opd_sym(symbol + 1, 0, CG_REF_CALL);

	/* Succeeded: the target. */
	return target;
}

/* Copies a block of memory in pieces of 4, 2 and 1 bytes, whatever its size. */
static void
i386_copy_inline(
	struct i386_isel *isel,
	const struct cg_operand *dst,
	const struct cg_operand *src,
	uint64_t size)
{
	struct cg_operand piece_destination;
	cg_reg temporary;
	uint64_t offset;
	unsigned piece;

	/* Moves the block through one general register, a piece at a time from the low end. */
	temporary = i386_new_register(isel);
	offset = 0;
	while (offset < size) {
		piece = 1;
		if (size - offset >= 4)
			piece = 4;
		else if (size - offset >= 2)
			piece = 2;

		if (piece == 4) {
			i386_emit2(isel, I386_MOV, cg_opd_reg(temporary, 4), i386_memory_at(src, (int64_t)offset, 4));
			i386_emit2(isel, I386_MOV, i386_memory_at(dst, (int64_t)offset, 4), cg_opd_reg(temporary, 4));
		} else if (piece == 2) {
			i386_emit2(isel, I386_MOVZX, cg_opd_reg(temporary, 4), i386_memory_at(src, (int64_t)offset, 2));
			i386_emit2(isel, I386_MOV, i386_memory_at(dst, (int64_t)offset, 2), cg_opd_reg(temporary, 2));
		} else {
			i386_emit2(isel, I386_MOVZX, cg_opd_reg(temporary, 4), i386_memory_at(src, (int64_t)offset, 1));
			piece_destination = i386_memory_at(dst, (int64_t)offset, 1);
			i386_store_byte(isel, &piece_destination, cg_opd_reg(temporary, 4));
		}

		offset += piece;
	}
}

/* Copies a block of memory inline when it is small, or by a call to memcpy when it is large. */
static void
i386_copy_memory(
	struct i386_isel *isel,
	const struct cg_operand *dst,
	const struct cg_operand *src,
	uint64_t size)
{
	cg_reg dst_reg;
	cg_reg src_reg;
	struct cg_operand destination_address;
	struct cg_operand source_address;
	struct cg_operand length;

	/* A small block is moved by instructions. */
	if (size <= I386_INLINE_BLOCK_LIMIT) {
		i386_copy_inline(isel, dst, src, size);
		return;
	}

	/* A large block is copied by the library. */
	dst_reg = i386_memory_address(isel, dst);
	src_reg = i386_memory_address(isel, src);
	destination_address = cg_opd_reg(dst_reg, 4);
	source_address = cg_opd_reg(src_reg, 4);
	length = cg_opd_imm((int64_t)size, 4);
	i386_lower_runtime_call(isel, "memcpy", &destination_address, &source_address, &length);
}

/*
 * Stores the low byte of a value to memory.  Only eax, ecx, edx and ebx have
 * a byte form, so a register's byte goes through edx; a constant is stored as
 * it is.
 */
static void
i386_store_byte(
	struct i386_isel *isel,
	const struct cg_operand *dst,
	struct cg_operand value)
{
	struct cg_operand destination;

	/* The access is one byte wide. */
	destination = *dst;
	destination.size = 1;

	/* A constant needs no register. */
	if (value.kind == CG_OPD_IMM) {
		i386_emit2(isel, I386_MOV, destination, cg_opd_imm(i386_sign_extend((uint64_t)value.u.imm, 1), 1));
		return;
	}

	/* A register's byte is moved through the register that has one. */
	i386_emit2(isel, I386_MOV, cg_opd_reg(I386_EDX, 4), value);
	i386_emit2(isel, I386_MOV, destination, cg_opd_reg(I386_EDX, 1));
}

/* Loads a value of a type from memory into the storage of an IR register. */
static void
i386_load_value(
	struct i386_isel *isel,
	enum ir_type type,
	ir_vreg result,
	const struct cg_operand *memory)
{
	unsigned words;
	unsigned word;

	/* A byte or a half is zero-extended into a whole register; the upper bits stay undefined to the readers anyway. */
	if (type == IR_I8 || type == IR_I16) {
		i386_emit2(isel, I386_MOVZX, i386_result_word(isel, result, 0), i386_memory_at(memory, 0, ir_type_size(type)));
		return;
	}

	/* Only the types that are one or two words are loaded: the extended floating types have no place here. */
	if (type != IR_I32 && type != IR_I64 && type != IR_F32 && type != IR_F64)
		zc_internal_error(__FILE__, __LINE__, "load of a type i386 has no register for");

	/* Moves each word to the register or the slot it lives in. */
	words = i386_word_count(type);
	for (word = 0;
	     word < words;
	     word++)
		i386_move_word(isel, i386_result_word(isel, result, word), i386_memory_at(memory, 4 * (int64_t)word, 4));
}

/* Stores an IR value of a type to memory. */
static void
i386_store_value(
	struct i386_isel *isel,
	enum ir_type type,
	const struct cg_operand *memory,
	const struct ir_operand *value)
{
	struct cg_operand source;
	unsigned words;
	unsigned word;

	/* A byte goes through the register that has a byte form. */
	if (type == IR_I8) {
		source = i386_value(isel, value, type);
		i386_store_byte(isel, memory, source);
		return;
	}

	/* A half is stored from its 16-bit register or as a constant. */
	if (type == IR_I16) {
		source = i386_value(isel, value, type);
		source.size = 2;
		i386_emit2(isel, I386_MOV, i386_memory_at(memory, 0, 2), source);
		return;
	}

	/* Only the types that are one or two words are stored. */
	if (type != IR_I32 && type != IR_I64 && type != IR_F32 && type != IR_F64)
		zc_internal_error(__FILE__, __LINE__, "store of a type i386 has no register for");

	/* Moves each word from the register, constant or slot it lives in. */
	words = i386_word_count(type);
	for (word = 0;
	     word < words;
	     word++) {
		source = i386_source_word(isel, value, type, word);
		i386_move_word(isel, i386_memory_at(memory, 4 * (int64_t)word, 4), source);
	}
}

/* Puts an operand (a register or a constant) into a register unless it is there already; the move leaves the flags alone. */
static void
i386_put_operand(
	struct i386_isel *isel,
	cg_reg dst,
	struct cg_operand source)
{
	/* A constant is moved in as an immediate. */
	if (source.kind == CG_OPD_IMM) {
		i386_move_constant(isel, dst, source.u.imm);
		return;
	}

	/* A register is moved unless it is the destination itself. */
	if (source.u.reg != dst)
		i386_emit2(isel, I386_MOV, cg_opd_reg(dst, 4), cg_opd_reg(source.u.reg, 4));
}

/* Lowers a copy of a register, a constant or a symbol address. */
static void
i386_lower_copy(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	unsigned words;
	unsigned word;

	/* The address of a symbol is made in the result. */
	if (inst->a[0].kind == IR_OPD_GLOBAL) {
		i386_lower_global_address(isel, isel->vreg_map[inst->result], inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
		return;
	}

	/* Any other value is moved a word at a time into the storage of the result. */
	words = i386_word_count(inst->type);
	for (word = 0;
	     word < words;
	     word++)
		i386_move_word(isel, i386_result_word(isel, inst->result, word), i386_source_word(isel, &inst->a[0], inst->type, word));
}

/* Lowers a constant of any type: its bits, a word at a time. */
static void
i386_lower_constant(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	unsigned words;
	unsigned word;

	/* The extended floating types have no place on this target. */
	if (inst->type == IR_F80 || inst->type == IR_F128)
		zc_internal_error(__FILE__, __LINE__, "constant of a type i386 has no register for");

	/* Moves each word of the bits into the register, half or slot the result lives in. */
	words = i386_word_count(inst->type);
	for (word = 0;
	     word < words;
	     word++)
		i386_move_word(isel, i386_result_word(isel, inst->result, word), cg_opd_imm(i386_constant_word(inst->imm_low, inst->type, word), 4));
}

/*
 * Lowers a two-address operation: copies the first operand into the result
 * and operates on it with the second.  When the second operand is the result
 * register itself, the operation is done in a new register and moved after.
 */
static void
i386_two_address(
	struct i386_isel *isel,
	uint32_t opcode,
	cg_reg result,
	struct cg_operand first,
	struct cg_operand second)
{
	cg_reg target;
	int first_is_target;

	target = result;
	first_is_target = 0;
	if (first.kind == CG_OPD_REG && first.u.reg == result)
		first_is_target = 1;

	/* The copy of the first operand into the result would destroy a second operand that lives there. */
	if (second.kind == CG_OPD_REG && second.u.reg == result && !first_is_target)
		target = i386_new_register(isel);

	/* Puts the first operand in the target unless it is there already. */
	i386_put_operand(isel, target, first);

	/* Operates on the target with the second operand. */
	i386_emit2(isel, opcode, cg_opd_reg(target, 4), second);

	/* Moves the answer to the result when it was made elsewhere. */
	if (target != result)
		i386_emit2(isel, I386_MOV, cg_opd_reg(result, 4), cg_opd_reg(target, 4));
}

/* Lowers a two-address integer operation of up to 32 bits; the upper bits of a narrow result are undefined. */
static void
i386_lower_binary(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand first;
	struct cg_operand second;
	uint32_t opcode;

	first = i386_value(isel, &inst->a[0], inst->type);
	second = i386_value(isel, &inst->a[1], inst->type);

	/* Picks the instruction. */
	switch (inst->op) {
	case IR_ADD:
		opcode = I386_ADD;
		break;

	case IR_SUB:
		opcode = I386_SUB;
		break;

	case IR_AND:
		opcode = I386_AND;
		break;

	case IR_OR:
		opcode = I386_OR;
		break;

	default:
		opcode = I386_XOR;
		break;
	}

	i386_two_address(isel, opcode, isel->vreg_map[inst->result], first, second);
}

/* Lowers the logical operations of a 64-bit value: the same operation on each half. */
static void
i386_lower_pair_logic(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand first;
	struct cg_operand second;
	struct cg_operand destination;
	uint32_t opcode;
	unsigned word;

	/* Picks the instruction. */
	opcode = I386_XOR;
	if (inst->op == IR_AND)
		opcode = I386_AND;
	else if (inst->op == IR_OR)
		opcode = I386_OR;

	/* Each half is a one-word operation of its own. */
	for (word = 0;
	     word < 2;
	     word++) {
		destination = i386_result_word(isel, inst->result, word);
		first = i386_source_word(isel, &inst->a[0], IR_I64, word);

		/* The complement takes one operand: it is made in the destination. */
		if (inst->op == IR_NOT) {
			i386_put_operand(isel, destination.u.reg, first);
			i386_emit1(isel, I386_NOT, destination);
			continue;
		}

		second = i386_source_word(isel, &inst->a[1], IR_I64, word);
		i386_two_address(isel, opcode, destination.u.reg, first, second);
	}
}

/* Lowers a negation or a complement of up to 32 bits. */
static void
i386_lower_unary(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	cg_reg result;
	uint32_t opcode;

	result = isel->vreg_map[inst->result];
	source = i386_value(isel, &inst->a[0], inst->type);

	/* Puts the operand in the result unless it is there already. */
	i386_put_operand(isel, result, source);

	/* Negates or complements the result in place. */
	opcode = I386_NOT;
	if (inst->op == IR_NEG)
		opcode = I386_NEG;

	i386_emit1(isel, opcode, cg_opd_reg(result, 4));
}

/* Lowers a multiplication of up to 32 bits: the low half of the product does not depend on the upper bits. */
static void
i386_lower_multiply(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand first;
	struct cg_operand second;
	struct cg_operand swap;
	cg_reg result;
	cg_reg temporary;

	/* A 64-bit product is a call, which the lowering of operations the target lacks has made already. */
	if (inst->type == IR_I64) {
		zc_error(isel->diag, &inst->loc, "%s: i386 multiplies 64-bit values by a call that the lowering of runtime operations makes", isel->out->name);
		return;
	}

	result = isel->vreg_map[inst->result];
	first = i386_value(isel, &inst->a[0], inst->type);
	second = i386_value(isel, &inst->a[1], inst->type);

	/* A constant factor goes second, where the three-operand form takes it. */
	if (first.kind == CG_OPD_IMM && second.kind != CG_OPD_IMM) {
		swap = first;
		first = second;
		second = swap;
	}

	/* A constant factor is multiplied into the result in one instruction; two constants put the first in a register. */
	if (second.kind == CG_OPD_IMM) {
		if (first.kind == CG_OPD_IMM) {
			temporary = i386_new_register(isel);
			i386_move_constant(isel, temporary, first.u.imm);
			first = cg_opd_reg(temporary, 4);
		}

		i386_emit3(isel, I386_IMUL3, cg_opd_reg(result, 4), first, second);
		return;
	}

	/* Any other product multiplies a register into a copy of the first factor. */
	i386_two_address(isel, I386_IMUL2, result, first, second);
}

/* Lowers division and remainder through eax and edx. */
static void
i386_lower_division(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand dividend;
	struct cg_operand divisor;
	cg_reg result;
	cg_reg wide;
	cg_reg answer;
	unsigned size;
	int is_signed;
	int wants_remainder;

	/* A 64-bit division is a call, which the lowering of runtime operations makes. */
	if (inst->type == IR_I64) {
		zc_error(isel->diag, &inst->loc, "%s: i386 divides 64-bit values by a call that the lowering of runtime operations makes", isel->out->name);
		return;
	}

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);
	is_signed = 0;
	if (inst->op == IR_SDIV || inst->op == IR_SREM)
		is_signed = 1;

	wants_remainder = 0;
	if (inst->op == IR_SREM || inst->op == IR_UREM)
		wants_remainder = 1;

	/* An 8-bit or 16-bit division is done in 32 bits, with both operands extended by the signedness of the operation. */
	if (size < 4) {
		wide = i386_widen(isel, &inst->a[0], inst->type, is_signed);
		dividend = cg_opd_reg(wide, 4);
		wide = i386_widen(isel, &inst->a[1], inst->type, is_signed);
		divisor = cg_opd_reg(wide, 4);
	} else {
		dividend = i386_value(isel, &inst->a[0], inst->type);
		divisor = i386_register_value(isel, &inst->a[1], inst->type);
	}

	/* The dividend goes to eax. */
	if (dividend.kind == CG_OPD_IMM)
		i386_move_constant(isel, I386_EAX, dividend.u.imm);
	else
		i386_emit2(isel, I386_MOV, cg_opd_reg(I386_EAX, 4), dividend);

	/* The upper half of the dividend is the sign of eax, or zero. */
	if (is_signed) {
		i386_emit2(isel, I386_CLTD, cg_opd_reg(I386_EDX, 4), cg_opd_reg(I386_EAX, 4));
	} else {
		i386_move_constant(isel, I386_EDX, 0);
	}

	/* Divides: the quotient is in eax and the remainder in edx. */
	if (is_signed)
		i386_emit3(isel, I386_IDIV, cg_opd_reg(I386_EAX, 4), cg_opd_reg(I386_EDX, 4), divisor);
	else
		i386_emit3(isel, I386_DIV, cg_opd_reg(I386_EAX, 4), cg_opd_reg(I386_EDX, 4), divisor);

	/* Takes the answer from the register the operation leaves it in. */
	answer = I386_EAX;
	if (wants_remainder)
		answer = I386_EDX;

	i386_emit2(isel, I386_MOV, cg_opd_reg(result, 4), cg_opd_reg(answer, 4));
}

/* Lowers a shift with its count in cl or an immediate. */
static void
i386_lower_shift(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand value;
	struct cg_operand count;
	cg_reg result;
	cg_reg wide;
	uint32_t opcode;
	uint64_t amount;
	unsigned size;
	int is_signed;

	/* A 64-bit shift by a constant is two halves; by a variable it is a call the lowering of runtime operations makes. */
	if (inst->type == IR_I64) {
		if (inst->a[1].kind == IR_OPD_IMM) {
			i386_pair_shift_imm(isel, inst);
		} else {
			zc_error(isel->diag, &inst->loc, "%s: i386 shifts 64-bit values by a variable count by a call that the lowering of runtime operations makes", isel->out->name);
		}

		return;
	}

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);
	opcode = I386_SHL;
	if (inst->op == IR_LSHR)
		opcode = I386_SHR;
	else if (inst->op == IR_ASHR)
		opcode = I386_SAR;

	/* A variable count goes to ecx first, whole, since only cl is read. */
	if (inst->a[1].kind != IR_OPD_IMM) {
		count = i386_value(isel, &inst->a[1], inst->type);
		i386_emit2(isel, I386_MOV, cg_opd_reg(I386_ECX, 4), count);
	}

	/* A right shift of a narrow value shifts its extension, since the upper bits of the register are undefined. */
	if (size < 4 && opcode != I386_SHL) {
		is_signed = 0;
		if (opcode == I386_SAR)
			is_signed = 1;

		wide = i386_widen(isel, &inst->a[0], inst->type, is_signed);
		value = cg_opd_reg(wide, 4);
	} else {
		value = i386_value(isel, &inst->a[0], inst->type);
	}

	/* Puts the value in the result. */
	i386_put_operand(isel, result, value);

	/* Shifts by an immediate, which the hardware reads modulo 32, or by cl. */
	if (inst->a[1].kind == IR_OPD_IMM) {
		amount = inst->a[1].u.imm & 31U;
		i386_emit2(isel, opcode, cg_opd_reg(result, 4), cg_opd_imm((int64_t)amount, 1));
	} else {
		i386_emit2(isel, opcode, cg_opd_reg(result, 4), cg_opd_reg(I386_ECX, 1));
	}
}

/* Lowers an integer comparison, fused with its branch when it is next. */
static void
i386_lower_icmp(
	struct i386_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	struct cg_operand first;
	struct cg_operand second;
	cg_reg wide;
	unsigned condition;
	unsigned size;
	uint64_t constant;
	int is_signed;

	if ((unsigned)inst->cond >= 10U)
		zc_internal_error(__FILE__, __LINE__, "integer comparison with a floating condition");

	/* A 64-bit comparison is made on the two halves. */
	if (inst->type == IR_I64) {
		i386_pair_compare(isel, inst, branch);
		return;
	}

	condition = i386_icmp_condition[inst->cond];
	size = ir_type_size(inst->type);

	if (size < 4) {
		/* A narrow value is compared in its 32-bit extension: signed for the ordered signed conditions, unsigned otherwise. */
		is_signed = 0;
		if (inst->cond == IR_SLT || inst->cond == IR_SLE || inst->cond == IR_SGT || inst->cond == IR_SGE)
			is_signed = 1;

		wide = i386_widen(isel, &inst->a[0], inst->type, is_signed);
		first = cg_opd_reg(wide, 4);
		if (inst->a[1].kind == IR_OPD_IMM) {
			constant = inst->a[1].u.imm;
			if (is_signed) {
				second = cg_opd_imm(i386_sign_extend(constant, size), 4);
			} else {
				constant &= ((uint64_t)1 << (size * 8)) - 1;
				second = cg_opd_imm((int64_t)constant, 4);
			}
		} else {
			wide = i386_widen(isel, &inst->a[1], inst->type, is_signed);
			second = cg_opd_reg(wide, 4);
		}
	} else {
		/* The first operand of a compare is a register, so a constant goes to one. */
		first = i386_register_value(isel, &inst->a[0], inst->type);
		second = i386_value(isel, &inst->a[1], inst->type);
	}

	i386_emit2(isel, I386_CMP, first, second);

	/* A fused branch jumps on the flags. */
	if (branch != NULL) {
		i386_emit2(isel, I386_JCC, cg_opd_imm((int64_t)condition, 4), cg_opd_block(i386_ir_block(isel, branch->a[1].u.block)));
		i386_emit1(isel, I386_JMP, cg_opd_block(i386_ir_block(isel, branch->a[2].u.block)));
		return;
	}

	/* Any other comparison makes its 0 or 1 from the flags, through the byte of eax that every register file has. */
	i386_emit2(isel, I386_SETCC, cg_opd_reg(I386_EAX, 1), cg_opd_imm((int64_t)condition, 4));
	i386_emit2(isel, I386_MOVZX, cg_opd_reg(isel->vreg_map[inst->result], 4), cg_opd_reg(I386_EAX, 1));
}

/* Lowers sign extension, zero extension and truncation between integers of up to 32 bits. */
static void
i386_lower_int_conversion(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	cg_reg result;
	unsigned from_size;
	uint64_t value;

	/* A conversion to or from 64 bits is on register pairs. */
	if (inst->type == IR_I64 || inst->from_type == IR_I64) {
		i386_pair_extend(isel, inst);
		return;
	}

	result = isel->vreg_map[inst->result];
	from_size = ir_type_size(inst->from_type);

	/* A constant is converted here. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		value = inst->a[0].u.imm;
		if (inst->op == IR_ZEXT)
			value &= ((uint64_t)1 << (from_size * 8)) - 1;
		else if (inst->op == IR_SEXT)
			value = (uint64_t)i386_sign_extend(value, from_size);

		i386_move_constant(isel, result, i386_sign_extend(value & 0xffffffffU, 4));
		return;
	}

	source = i386_value(isel, &inst->a[0], inst->from_type);

	/* A truncation keeps the register as it is; the readers of the narrow value ignore the upper bits. */
	if (inst->op == IR_TRUNC) {
		i386_put_operand(isel, result, source);
		return;
	}

	/* A half is extended by its 16-bit register. */
	if (inst->op == IR_SEXT && from_size == 2) {
		i386_emit2(isel, I386_MOVSX, cg_opd_reg(result, 4), cg_opd_reg(source.u.reg, 2));
		return;
	}

	/* A byte is extended by shifting it to the top and back, since a byte register is not always at hand. */
	if (inst->op == IR_SEXT) {
		i386_put_operand(isel, result, source);
		i386_emit2(isel, I386_SHL, cg_opd_reg(result, 4), cg_opd_imm(24, 1));
		i386_emit2(isel, I386_SAR, cg_opd_reg(result, 4), cg_opd_imm(24, 1));
		return;
	}

	/* A zero extension clears the bits above the source. */
	i386_put_operand(isel, result, source);
	i386_emit2(isel, I386_AND, cg_opd_reg(result, 4), cg_opd_imm((int64_t)(((uint64_t)1 << (from_size * 8)) - 1), 4));
}

/* Lowers the floating-point operations: the x87 sequences, or the sign flip of software floating point. */
static void
i386_lower_float(
	struct i386_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	/* The negation of a software value flips a bit of an integer register. */
	if (inst->op == IR_FNEG && isel->soft_float) {
		i386_soft_fneg(isel, inst);
		return;
	}

	/* The other operations of software floating point have been made calls before selection. */
	if (isel->soft_float) {
		zc_error(isel->diag, &inst->loc, "%s: software floating point does %s by a call that the lowering of runtime operations makes", isel->out->name, ir_op_name(inst->op));
		return;
	}

	/* The x87 does the rest: arithmetic and negation, comparison, conversion. */
	switch (inst->op) {
	case IR_FCMP:
		i386_x87_compare(isel, inst, next);
		break;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_FNEG:
		i386_x87_arith(isel, inst);
		break;

	default:
		i386_x87_convert(isel, inst);
		break;
	}
}

/* Lowers a load of each size and type. */
static void
i386_lower_load(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;

	/* The access is as wide as the type: the loading sets the width of each piece it reads. */
	source = i386_address(isel, &inst->a[0], inst->offset, I386_WORD);
	i386_load_value(isel, inst->type, inst->result, &source);
}

/* Lowers a store of each size and type. */
static void
i386_lower_store(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand destination;

	/* The access is as wide as the type: the storing sets the width of each piece it writes. */
	destination = i386_address(isel, &inst->a[0], inst->offset, I386_WORD);
	i386_store_value(isel, inst->type, &destination, &inst->a[1]);
}

/* Lowers a block copy inline or as a call to memcpy. */
static void
i386_lower_memcpy(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand destination;
	struct cg_operand source;

	/* The pieces are written in sizes the machine accepts at any address, so the alignment is not needed. */
	destination = i386_address(isel, &inst->a[0], 0, I386_WORD);
	source = i386_address(isel, &inst->a[1], 0, I386_WORD);
	i386_copy_memory(isel, &destination, &source, inst->size);
}

/* Lowers a block fill inline or as a call to memset. */
static void
i386_lower_memset(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand destination;
	struct cg_operand value;
	struct cg_operand destination_address;
	struct cg_operand piece_destination;
	struct cg_operand length;
	cg_reg dst_reg;
	cg_reg pattern;
	uint64_t byte_value;
	uint64_t offset;
	unsigned piece;
	int64_t word_value;

	destination = i386_address(isel, &inst->a[0], 0, I386_WORD);
	value = i386_value(isel, &inst->a[1], IR_I32);

	/* A large fill is done by the library. */
	if (inst->size > I386_INLINE_BLOCK_LIMIT) {
		dst_reg = i386_memory_address(isel, &destination);
		destination_address = cg_opd_reg(dst_reg, 4);
		length = cg_opd_imm((int64_t)inst->size, 4);
		i386_lower_runtime_call(isel, "memset", &destination_address, &value, &length);
		return;
	}

	/* A constant byte is repeated into the four bytes of a word at compile time. */
	pattern = CG_REG_NONE;
	word_value = 0;
	if (value.kind == CG_OPD_IMM) {
		byte_value = (uint64_t)value.u.imm & 0xffU;
		word_value = i386_sign_extend(byte_value * 0x01010101UL, 4);
	} else {
		/* A byte in a register is repeated by multiplying it by 0x01010101. */
		pattern = i386_new_register(isel);
		i386_emit2(isel, I386_MOV, cg_opd_reg(pattern, 4), value);
		i386_emit2(isel, I386_AND, cg_opd_reg(pattern, 4), cg_opd_imm(255, 4));
		i386_emit3(isel, I386_IMUL3, cg_opd_reg(pattern, 4), cg_opd_reg(pattern, 4), cg_opd_imm(0x01010101, 4));
	}

	/* Writes the pattern a word, a half and a byte at a time. */
	offset = 0;
	while (offset < inst->size) {
		piece = 1;
		if (inst->size - offset >= 4)
			piece = 4;
		else if (inst->size - offset >= 2)
			piece = 2;

		if (pattern == CG_REG_NONE && piece == 4)
			i386_emit2(isel, I386_MOV, i386_memory_at(&destination, (int64_t)offset, 4), cg_opd_imm(word_value, 4));
		else if (pattern == CG_REG_NONE && piece == 2)
			i386_emit2(isel, I386_MOV, i386_memory_at(&destination, (int64_t)offset, 2), cg_opd_imm(i386_sign_extend((uint64_t)word_value & 0xffffU, 2), 2));
		else if (pattern == CG_REG_NONE)
			i386_emit2(isel, I386_MOV, i386_memory_at(&destination, (int64_t)offset, 1), cg_opd_imm(i386_sign_extend((uint64_t)word_value & 0xffU, 1), 1));
		else if (piece == 4)
			i386_emit2(isel, I386_MOV, i386_memory_at(&destination, (int64_t)offset, 4), cg_opd_reg(pattern, 4));
		else if (piece == 2)
			i386_emit2(isel, I386_MOV, i386_memory_at(&destination, (int64_t)offset, 2), cg_opd_reg(pattern, 2));
		else {
			piece_destination = i386_memory_at(&destination, (int64_t)offset, 1);
			i386_store_byte(isel, &piece_destination, cg_opd_reg(pattern, 4));
		}

		offset += piece;
	}
}

/* Lowers a stack allocation. */
static void
i386_lower_alloca(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand size;
	cg_reg rounded;
	unsigned align;
	unsigned extra;

	/* A larger alignment than this is not rounded for. */
	if (inst->align > I386_ALLOCA_ALIGN_LIMIT)
		zc_error(isel->diag, &inst->loc, "%s: an alloca aligned to more than %u bytes is not supported", isel->out->name, I386_ALLOCA_ALIGN_LIMIT);

	/* Every block is aligned to 16 at least, as the blocks of the other x86 target are. */
	align = inst->align;
	if (align < I386_ALLOCA_ALIGN_LIMIT)
		align = I386_ALLOCA_ALIGN_LIMIT;

	/* esp is kept a multiple of 4 only, so the block has the alignment less 4 bytes more. */
	extra = align - I386_SLOT_ALIGN;

	/* Rounds the size up to a multiple of 4. */
	size = i386_value(isel, &inst->a[0], IR_I32);
	rounded = i386_new_register(isel);
	i386_put_operand(isel, rounded, size);
	i386_emit2(isel, I386_ADD, cg_opd_reg(rounded, 4), cg_opd_imm((int64_t)extra + 3, 4));
	i386_emit2(isel, I386_AND, cg_opd_reg(rounded, 4), cg_opd_imm(-4, 4));

	/* Moves the stack pointer down; the block is at the bottom of what is left, above the outgoing arguments. */
	i386_emit2(isel, I386_SUB, cg_opd_reg(I386_ESP, 4), cg_opd_reg(rounded, 4));
	i386_emit1(isel, I386_ALLOCA_ADDR, cg_opd_reg(isel->vreg_map[inst->result], 4));

	/* The address of the block is rounded up inside the extra bytes. */
	i386_emit2(isel, I386_ADD, cg_opd_reg(isel->vreg_map[inst->result], 4), cg_opd_imm((int64_t)align - 1, 4));
	i386_emit2(isel, I386_AND, cg_opd_reg(isel->vreg_map[inst->result], 4), cg_opd_imm(-(int64_t)align, 4));

	/* The slots stay reachable from the frame pointer while the stack pointer moves. */
	isel->out->needs_frame_pointer = 1;
}

/*
 * Calls a function of the target's runtime (memcpy, memset) with three word
 * arguments and no result.  The arguments are stored in the outgoing
 * argument area like those of any call.
 */
static void
i386_lower_runtime_call(
	struct i386_isel *isel,
	const char *name,
	const struct cg_operand *first,
	const struct cg_operand *second,
	const struct cg_operand *third)
{
	struct cg_inst *call;
	struct cg_operand values[3];
	struct cg_operand source;
	uint32_t symbol;
	unsigned number;

	/* The three values are the arguments, each as a whole register or a constant. */
	values[0] = *first;
	values[1] = *second;
	values[2] = *third;

	/* Three words are 12 bytes, which the argument area rounds up to 16. */
	if (isel->max_call_stack < 16)
		isel->max_call_stack = 16;

	/* Stores each argument at its word of the outgoing area. */
	for (number = 0;
	     number < 3;
	     number++) {
		source = values[number];
		if (source.kind == CG_OPD_REG)
			source = cg_opd_reg(source.u.reg, 4);

		i386_emit2(isel, I386_MOV, cg_opd_mem(I386_ESP, CG_REG_NONE, 1, 4 * (int64_t)number, 4), source);
	}

	/* Finds the function the module was started with and calls it. */
	symbol = ir_module_runtime_symbol(isel->module, name);
	call = i386_append(isel, I386_CALL, 2);
	call->op[0] = i386_call_target(isel, symbol);
	call->op[1] = cg_opd_imm(16, 4);
	isel->out->has_calls = 1;
}

/* Stores one argument at its place in the outgoing argument area. */
static void
i386_store_argument(
	struct i386_isel *isel,
	const struct ir_call_arg *arg,
	const struct i386_arg_loc *loc)
{
	struct cg_operand destination;
	struct cg_operand source;
	cg_reg widened;

	destination = cg_opd_mem(I386_ESP, CG_REG_NONE, 1, (int64_t)loc->stack_offset, 4);

	/* An aggregate is copied whole, inline whatever its size: a call of memcpy would use the very words being filled. */
	if (arg->type == IR_BLK) {
		source = i386_address(isel, &arg->value, 0, I386_WORD);
		i386_copy_inline(isel, &destination, &source, arg->agg->size);
		return;
	}

	/* A narrow integer is widened to a word by the signedness of its C type before it is stored. */
	if (arg->type == IR_I8 || arg->type == IR_I16) {
		if (arg->ext != IR_EXT_NONE) {
			widened = i386_widen(isel, &arg->value, arg->type, arg->ext == IR_EXT_SIGN);
			source = cg_opd_reg(widened, 4);
		} else {
			source = i386_value(isel, &arg->value, arg->type);
		}

		i386_emit2(isel, I386_MOV, destination, source);
		return;
	}

	/* Any other scalar is stored a word at a time. */
	i386_store_value(isel, arg->type, &destination, &arg->value);
}

/* Makes the words of one argument that regparm passes in registers, as registers or immediates in sources by register. */
static void
i386_regparm_sources(
	struct i386_isel *isel,
	const struct ir_inst *inst,
	const struct ir_call_arg *arg,
	const struct i386_arg_loc *loc,
	struct cg_operand *sources)
{
	cg_reg widened;
	unsigned word;

	if (loc->reg_count == 0)
		return;

	if (arg->type == IR_BLK) {
		zc_error(isel->diag, &inst->loc, "an aggregate argument of a function with the regparm attribute is not supported");
		for (word = 0;
		     word < loc->reg_count;
		     word++)
			sources[loc->reg_index + word] = cg_opd_imm(0, 4);
		return;
	}

	if ((arg->type == IR_I8 || arg->type == IR_I16) && arg->ext != IR_EXT_NONE) {
		widened = i386_widen(isel, &arg->value, arg->type, arg->ext == IR_EXT_SIGN);
		sources[loc->reg_index] = cg_opd_reg(widened, 4);
		return;
	}

	for (word = 0;
	     word < loc->reg_count;
	     word++)
		sources[loc->reg_index + word] = i386_source_word(isel, &arg->value, arg->type, word);
}

/* Takes the result of a call from the registers or the x87 stack it comes back in. */
static void
i386_take_call_result(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_call *call;
	unsigned size;
	unsigned words;
	int in_slot;

	call = inst->call;

	/* Nothing comes back from a void function, and an aggregate was stored where the caller wanted it. */
	if (call->ret_type == IR_VOID || call->ret_type == IR_BLK)
		return;

	/* A hardware-floating value is on the x87 stack; it must be taken off even when nobody uses it. */
	in_slot = i386_in_fp_slot(isel, call->ret_type);
	if (in_slot) {
		size = ir_type_size(call->ret_type);
		if (inst->result != 0 && isel->use_count[inst->result] != 0)
			i386_emit2(isel, I386_FSTP, cg_opd_slot((uint32_t)isel->fp_slot[inst->result], 0, size), cg_opd_imm((int64_t)size, 4));
		else
			i386_emit0(isel, I386_FPOP);

		return;
	}

	/* A value nobody wants needs no copy. */
	if (inst->result == 0)
		return;

	/* The low word is in eax; a 64-bit value has its high word in edx. */
	words = i386_word_count(call->ret_type);
	i386_emit2(isel, I386_MOV, i386_result_word(isel, inst->result, 0), cg_opd_reg(I386_EAX, 4));
	if (words == 2)
		i386_emit2(isel, I386_MOV, i386_result_word(isel, inst->result, 1), cg_opd_reg(I386_EDX, 4));
}

/* Lowers a call by the calling convention: arguments on the stack, the call and the result. */
static void
i386_lower_call(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_call *call;
	struct i386_call_layout layout;
	struct cg_operand target;
	struct cg_operand result_memory;
	struct cg_inst *call_inst;
	enum ir_type *types;
	const struct ir_agg **aggs;
	cg_reg hidden_address;
	struct cg_operand sources[3];
	unsigned count;
	unsigned number;
	unsigned word;
	int in_registers;

	call = inst->call;
	count = call->arg_count;

	/* The arrays the layout reads, one entry per argument. */
	types = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(enum ir_type), sizeof(enum ir_type));
	aggs = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(const struct ir_agg *), sizeof(const struct ir_agg *));
	for (number = 0;
	     number < count;
	     number++) {
		types[number] = call->args[number].type;
		aggs[number] = call->args[number].agg;
	}

	/* Places the arguments and the result by the calling convention. */
	i386_layout_call(count, types, (const struct ir_agg *const *)aggs, call->ret_type, call->ret_agg, isel->soft_float, isel->arena, &layout);
	if (IR_CC_REGPARM_COUNT(call->call_conv) != 0 && !call->variadic)
		i386_layout_regparm(&layout, types, (const struct ir_agg *const *)aggs, IR_CC_REGPARM_COUNT(call->call_conv));
	if (layout.stack_bytes > isel->max_call_stack)
		isel->max_call_stack = layout.stack_bytes;

	/* The callee is a symbol, or a register the call reads. */
	if (call->callee.kind == IR_OPD_GLOBAL)
		target = i386_call_target(isel, call->callee.u.global.symbol);
	else
		target = i386_register_value(isel, &call->callee, IR_I32);

	/* The address of a result in memory is the first word of the arguments. */
	hidden_address = CG_REG_NONE;
	if (layout.ret.by_hidden_pointer) {
		result_memory = i386_address(isel, &call->ret_address, 0, I386_WORD);
		hidden_address = i386_memory_address(isel, &result_memory);
		if (!layout.hidden_in_register)
			i386_emit2(isel, I386_MOV, cg_opd_mem(I386_ESP, CG_REG_NONE, 1, 0, 4), cg_opd_reg(hidden_address, 4));
	}

	/* A _Complex float comes back in registers; its address is made before the call, which keeps eax and edx for the stores. */
	in_registers = call->ret_type == IR_BLK && !layout.ret.by_hidden_pointer;
	if (in_registers)
		result_memory = i386_address(isel, &call->ret_address, 0, I386_WORD);

	/* Stores the arguments that go on the stack. */
	for (number = 0;
	     number < count;
	     number++) {
		if (layout.args[number].reg_count == 0)
			i386_store_argument(isel, &call->args[number], &layout.args[number]);
	}

	/* The words regparm puts in registers are made first, then moved in together just before the call. */
	if (layout.regs_used != 0) {
		if (layout.hidden_in_register)
			sources[0] = cg_opd_reg(hidden_address, 4);
		for (number = 0;
		     number < count;
		     number++)
			i386_regparm_sources(isel, inst, &call->args[number], &layout.args[number], sources);
		for (word = 0;
		     word < layout.regs_used;
		     word++)
			i386_emit2(isel, I386_MOV, cg_opd_reg(i386_regparm_registers[word], 4), sources[word]);
	}

	/* The call names the size of the argument area, which the frame must hold, and how many registers carry arguments. */
	call_inst = i386_append(isel, I386_CALL, layout.regs_used != 0 ? 3 : 2);
	call_inst->op[0] = target;
	call_inst->op[1] = cg_opd_imm((int64_t)layout.stack_bytes, 4);
	if (layout.regs_used != 0)
		call_inst->op[2] = cg_opd_imm((int64_t)layout.regs_used, 4);
	isel->out->has_calls = 1;

	/* The callee popped the hidden pointer, which lowered the stack pointer below the argument area; puts it back. */
	if (layout.callee_pops != 0)
		i386_emit1(isel, I386_SP_ADJUST, cg_opd_imm(-(int64_t)layout.callee_pops, 4));

	/* Takes the result from where it comes back. */
	i386_take_call_result(isel, inst);

	/* The two words of a _Complex float in edx:eax go to the buffer of the result. */
	if (in_registers) {
		i386_emit2(isel, I386_MOV, i386_memory_at(&result_memory, 0, 4), cg_opd_reg(I386_EAX, 4));
		i386_emit2(isel, I386_MOV, i386_memory_at(&result_memory, 4, 4), cg_opd_reg(I386_EDX, 4));
	}
}

/* Lowers a return by the calling convention. */
static void
i386_lower_return(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand value;
	struct cg_operand object;
	struct cg_operand destination;
	enum ir_type type;
	enum ir_ext ext;
	cg_reg widened;
	unsigned size;
	unsigned words;
	unsigned mask;
	int in_slot;

	type = isel->func->ret_type;
	mask = 0;

	if (type == IR_VOID) {
		/* Nothing is returned. */
		i386_emit1(isel, I386_RET, cg_opd_imm(0, 4));
		return;
	}

	if (type == IR_BLK && !isel->params.ret.by_hidden_pointer) {
		/* A _Complex float is read from the object into eax and edx. */
		object = i386_address(isel, &inst->a[0], 0, I386_WORD);
		i386_emit2(isel, I386_MOV, cg_opd_reg(I386_EAX, 4), i386_memory_at(&object, 0, 4));
		i386_emit2(isel, I386_MOV, cg_opd_reg(I386_EDX, 4), i386_memory_at(&object, 4, 4));
		i386_emit1(isel, I386_RET, cg_opd_imm(3, 4));
		return;
	}

	if (type == IR_BLK) {
		/* The caller's buffer gets the bytes, and eax carries its address back; the callee pops the hidden pointer. */
		object = i386_address(isel, &inst->a[0], 0, I386_WORD);
		destination = cg_opd_mem(isel->hidden_return, CG_REG_NONE, 1, 0, 4);
		i386_copy_memory(isel, &destination, &object, isel->func->ret_agg->size);
		i386_emit2(isel, I386_MOV, cg_opd_reg(I386_EAX, 4), cg_opd_reg(isel->hidden_return, 4));
		if (isel->params.hidden_in_register)
			i386_emit1(isel, I386_RET, cg_opd_imm(1, 4));
		else
			i386_emit1(isel, I386_RET_POP, cg_opd_imm(4, 4));
		return;
	}

	in_slot = i386_in_fp_slot(isel, type);
	if (in_slot) {
		/* A hardware-floating value comes back on the x87 stack. */
		size = ir_type_size(type);
		i386_emit2(isel, I386_FLD, cg_opd_slot((uint32_t)isel->fp_slot[inst->a[0].u.vreg], 0, size), cg_opd_imm((int64_t)size, 4));
		i386_emit1(isel, I386_RET, cg_opd_imm(0, 4));
		return;
	}

	words = i386_word_count(type);
	if (words == 2) {
		/* A 64-bit value, and a double in software, comes back in edx:eax. */
		i386_move_word(isel, cg_opd_reg(I386_EAX, 4), i386_source_word(isel, &inst->a[0], type, 0));
		i386_move_word(isel, cg_opd_reg(I386_EDX, 4), i386_source_word(isel, &inst->a[0], type, 1));
		i386_emit1(isel, I386_RET, cg_opd_imm(3, 4));
		return;
	}

	/* A word goes to eax; a narrow one is widened by the signedness of the C type. */
	mask = 1;
	size = ir_type_size(type);
	ext = isel->func->ret_ext;
	if (size < 4 && ext != IR_EXT_NONE) {
		widened = i386_widen(isel, &inst->a[0], type, ext == IR_EXT_SIGN);
		i386_emit2(isel, I386_MOV, cg_opd_reg(I386_EAX, 4), cg_opd_reg(widened, 4));
	} else {
		value = i386_source_word(isel, &inst->a[0], type, 0);
		i386_move_word(isel, cg_opd_reg(I386_EAX, 4), value);
	}

	/* The return reads the registers the result is in. */
	i386_emit1(isel, I386_RET, cg_opd_imm((int64_t)mask, 4));
}

/* Lowers an unconditional or conditional branch. */
static void
i386_lower_branch(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand condition;
	uint32_t target;
	uint64_t bits;

	/* An unreachable block ends in a jump to itself, since a block needs a terminator. */
	if (inst->op == IR_UNREACHABLE) {
		if ((inst->flags & IR_FLAG_TRAP) != 0)
			i386_append(isel, I386_UD2, 0);

		i386_emit1(isel, I386_JMP, cg_opd_block(isel->current));
		return;
	}

	/* A jump goes to the block of its target. */
	if (inst->op == IR_BR) {
		i386_emit1(isel, I386_JMP, cg_opd_block(i386_ir_block(isel, inst->a[0].u.block)));
		return;
	}

	/* A branch on a constant goes one way. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		bits = inst->a[0].u.imm & 0xffffffffU;
		target = inst->a[2].u.block;
		if (bits != 0)
			target = inst->a[1].u.block;

		i386_emit1(isel, I386_JMP, cg_opd_block(i386_ir_block(isel, target)));
		return;
	}

	/* A branch on a value tests it against zero and jumps to the true block when it is not. */
	condition = i386_register_value(isel, &inst->a[0], IR_I32);
	i386_emit2(isel, I386_TEST, condition, condition);
	i386_emit2(isel, I386_JCC, cg_opd_imm(I386_CC_NE, 4), cg_opd_block(i386_ir_block(isel, inst->a[1].u.block)));
	i386_emit1(isel, I386_JMP, cg_opd_block(i386_ir_block(isel, inst->a[2].u.block)));
}

/* Lowers a switch as a jump table or a compare chain. */
static void
i386_lower_switch(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_switch *table;
	struct cg_operand value;
	cg_reg wide;
	uint64_t mask;
	uint64_t wanted;
	uint64_t span;
	uint32_t target;
	unsigned size;
	unsigned number;

	table = inst->switch_table;
	size = ir_type_size(inst->type);
	mask = ~(uint64_t)0;
	if (size < 8)
		mask = ((uint64_t)1 << (size * 8)) - 1;

	/* A switch on a constant goes to the one block that matches. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		wanted = inst->a[0].u.imm & mask;
		target = table->default_block;
		for (number = 0;
		     number < table->case_count;
		     number++) {
			if (table->cases[number].value == wanted)
				target = table->cases[number].block;
		}

		i386_emit1(isel, I386_JMP, cg_opd_block(i386_ir_block(isel, target)));
		return;
	}

	/* A 64-bit value is compared half by half. */
	if (inst->type == IR_I64) {
		i386_lower_switch_pair(isel, inst);
		return;
	}

	/* A narrow value is compared in its zero extension. */
	if (size < 4) {
		wide = i386_widen(isel, &inst->a[0], inst->type, 0);
		value = cg_opd_reg(wide, 4);
	} else {
		value = i386_register_value(isel, &inst->a[0], inst->type);
	}

	/* Many cases that are close together are a table indexed by the value. */
	if (table->case_count >= 4) {
		span = table->cases[table->case_count - 1].value - table->cases[0].value;
		if (span < I386_JUMP_TABLE_LIMIT && span + 1 <= 3 * (uint64_t)table->case_count) {
			i386_lower_switch_table(isel, inst, value.u.reg);
			return;
		}
	}

	i386_lower_switch_chain(isel, inst, value.u.reg);
}

/* Lowers a switch as a jump table: the value is made an index, a range check sends the rest to the default. */
static void
i386_lower_switch_table(
	struct i386_isel *isel,
	const struct ir_inst *inst,
	cg_reg value)
{
	const struct ir_switch *table;
	cg_reg index;
	uint32_t table_block;
	uint64_t first;
	uint64_t span;
	uint64_t wanted;
	uint64_t entry;
	uint32_t target;
	unsigned table_number;
	unsigned case_number;

	table = inst->switch_table;
	first = table->cases[0].value;
	span = table->cases[table->case_count - 1].value - first;

	/* The first case becomes index 0. */
	index = i386_new_register(isel);
	i386_emit2(isel, I386_MOV, cg_opd_reg(index, 4), cg_opd_reg(value, 4));
	if (first != 0)
		i386_emit2(isel, I386_SUB, cg_opd_reg(index, 4), cg_opd_imm(i386_sign_extend(first & 0xffffffffU, 4), 4));

	/* An index above the last case goes to the default; the table is in a block of its own. */
	table_block = i386_new_block(isel);
	i386_emit2(isel, I386_CMP, cg_opd_reg(index, 4), cg_opd_imm((int64_t)span, 4));
	i386_emit2(isel, I386_JCC, cg_opd_imm(I386_CC_A, 4), cg_opd_block(i386_ir_block(isel, table->default_block)));
	i386_emit1(isel, I386_JMP, cg_opd_block(table_block));

	/* The table block jumps through the table, which has one entry for every value from the first to the last case. */
	isel->current = table_block;
	table_number = isel->jump_table_count;
	isel->jump_table_count++;
	i386_emit2(isel, I386_JMP_TABLE, cg_opd_reg(index, 4), cg_opd_imm((int64_t)table_number, 4));

	case_number = 0;
	for (entry = 0;
	     entry <= span;
	     entry++) {
		wanted = first + entry;
		target = table->default_block;
		if (table->cases[case_number].value == wanted) {
			target = table->cases[case_number].block;
			if (case_number + 1 < table->case_count)
				case_number++;
		}

		i386_emit1(isel, I386_JT_TARGET, cg_opd_block(i386_ir_block(isel, target)));
	}
}

/* Lowers a switch as a chain of compares, each in a block of its own, ending in a jump to the default. */
static void
i386_lower_switch_chain(
	struct i386_isel *isel,
	const struct ir_inst *inst,
	cg_reg value)
{
	const struct ir_switch *table;
	unsigned number;
	uint32_t next_block;

	table = inst->switch_table;

	/* Compares the value with each case value in turn. */
	for (number = 0;
	     number < table->case_count;
	     number++) {
		i386_emit2(isel, I386_CMP, cg_opd_reg(value, 4), cg_opd_imm(i386_sign_extend(table->cases[number].value & 0xffffffffU, 4), 4));
		i386_emit2(isel, I386_JCC, cg_opd_imm(I386_CC_E, 4), cg_opd_block(i386_ir_block(isel, table->cases[number].block)));

		/* A mismatch goes on to the next compare, which sits in a new block. */
		if (number + 1 < table->case_count) {
			next_block = i386_new_block(isel);
			i386_emit1(isel, I386_JMP, cg_opd_block(next_block));
			isel->current = next_block;
		}
	}

	/* No case matched. */
	i386_emit1(isel, I386_JMP, cg_opd_block(i386_ir_block(isel, table->default_block)));
}

/* Lowers a switch on a 64-bit value as a chain of compares of both halves. */
static void
i386_lower_switch_pair(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_switch *table;
	struct cg_operand low;
	struct cg_operand high;
	uint32_t next_block;
	uint32_t high_block;
	unsigned number;
	int last;

	table = inst->switch_table;
	low = i386_source_word(isel, &inst->a[0], IR_I64, 0);
	high = i386_source_word(isel, &inst->a[0], IR_I64, 1);

	/* Compares the two halves with each case value in turn: the low halves first, and the high halves in a block of their own. */
	for (number = 0;
	     number < table->case_count;
	     number++) {
		last = 0;
		if (number + 1 == table->case_count)
			last = 1;

		/* A mismatch goes on to the next case, or to the default after the last. */
		if (last)
			next_block = i386_ir_block(isel, table->default_block);
		else
			next_block = i386_new_block(isel);

		high_block = i386_new_block(isel);
		i386_emit2(isel, I386_CMP, low, cg_opd_imm(i386_constant_word(table->cases[number].value, IR_I64, 0), 4));
		i386_emit2(isel, I386_JCC, cg_opd_imm(I386_CC_NE, 4), cg_opd_block(next_block));
		i386_emit1(isel, I386_JMP, cg_opd_block(high_block));

		isel->current = high_block;
		i386_emit2(isel, I386_CMP, high, cg_opd_imm(i386_constant_word(table->cases[number].value, IR_I64, 1), 4));
		i386_emit2(isel, I386_JCC, cg_opd_imm(I386_CC_E, 4), cg_opd_block(i386_ir_block(isel, table->cases[number].block)));
		i386_emit1(isel, I386_JMP, cg_opd_block(next_block));

		if (!last)
			isel->current = next_block;
	}

	/* A switch with no case goes to the default. */
	if (table->case_count == 0)
		i386_emit1(isel, I386_JMP, cg_opd_block(i386_ir_block(isel, table->default_block)));
}

/* Lowers va_start: the list is a pointer to the first argument after the named ones. */
static void
i386_lower_vastart(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand list;
	cg_reg first_unnamed;

	/* A function that does not take "..." has no unnamed arguments to start. */
	if (!isel->func->variadic) {
		zc_error(isel->diag, &inst->loc, "%s: va_start in a function that is not variadic", isel->out->name);
		return;
	}

	/* The first unnamed argument follows the named ones in the caller's argument area. */
	list = i386_address(isel, &inst->a[0], 0, I386_WORD);
	first_unnamed = i386_new_register(isel);
	i386_emit2(isel, I386_LEA, cg_opd_reg(first_unnamed, 4), cg_opd_mem(I386_EBP, CG_REG_NONE, 1, (int64_t)i386_va_start_offset(&isel->params), 4));
	i386_emit2(isel, I386_MOV, list, cg_opd_reg(first_unnamed, 4));
}

/* Lowers va_arg: the argument is where the list points, and the list moves past it. */
static void
i386_lower_vaarg(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand list;
	struct cg_operand argument;
	struct cg_operand destination;
	cg_reg pointer;
	uint64_t size;

	/* Takes the pointer to the next argument. */
	list = i386_address(isel, &inst->a[0], 0, I386_WORD);
	pointer = i386_new_register(isel);
	i386_emit2(isel, I386_MOV, cg_opd_reg(pointer, 4), list);

	/* Reads the argument where the pointer is: a scalar into the result, an aggregate into the object the instruction names. */
	argument = cg_opd_mem(pointer, CG_REG_NONE, 1, 0, 4);
	if (inst->type == IR_BLK) {
		destination = i386_address(isel, &inst->a[1], 0, I386_WORD);
		i386_copy_memory(isel, &destination, &argument, inst->agg->size);
	} else {
		i386_load_value(isel, inst->type, inst->result, &argument);
	}

	/* Moves the list past the argument, a multiple of 4 bytes. */
	size = i386_va_arg_size(inst->type, inst->agg);
	i386_emit2(isel, I386_ADD, cg_opd_reg(pointer, 4), cg_opd_imm((int64_t)size, 4));
	i386_emit2(isel, I386_MOV, list, cg_opd_reg(pointer, 4));
}

/*
 * Returns the register a constraint letter names (a, b, c, d, S and D are
 * eax, ebx, ecx, edx, esi and edi), or CG_REG_NONE for any other letter.
 *
 * Values referenced: GCC 14 manual, gcc.gnu.org/onlinedocs/gcc-14.2.0/gcc/
 * Machine-Constraints.html (the public user documentation, not code), x86
 * family (a, b, c, d, S and D name the a, b, c, d, si and di registers).
 * The choice of the other registers is this compiler's own (the allocation
 * order).
 */
static cg_reg
i386_asm_fixed_register(
	char letter)
{
	cg_reg reg;

	/* Each of the six letters names one register. */
	switch (letter) {
	case 'a':
		reg = I386_EAX;
		break;
	case 'b':
		reg = I386_EBX;
		break;
	case 'c':
		reg = I386_ECX;
		break;
	case 'd':
		reg = I386_EDX;
		break;
	case 'S':
		reg = I386_ESI;
		break;
	case 'D':
		reg = I386_EDI;
		break;
	default:
		reg = CG_REG_NONE;
		break;
	}

	/* Succeeded: the register, or none. */
	return reg;
}

/* Returns the register a canonical register name of the asm table stands for (its 32-bit name), or CG_REG_NONE. */
static cg_reg
i386_asm_clobber_register(
	const char *name)
{
	cg_reg reg;

	/* The registers are compared by their 32-bit names. */
	for (reg = I386_EAX;
	     reg <= I386_EDI;
	     reg++) {
		if (strcmp(name, i386_register_name(reg, 4)) == 0)
			return reg;
	}

	/* Succeeded: the name is no register. */
	return CG_REG_NONE;
}

/* Returns the first register of an allocation table that is not in the set avoid (one bit per register), or CG_REG_NONE. */
static cg_reg
i386_asm_first_free(
	const cg_reg *table,
	uint64_t avoid)
{
	unsigned position;

	/* Walks the table in its preference order. */
	for (position = 0;
	     table[position] != CG_REG_NONE;
	     position++) {
		if (((avoid >> table[position]) & 1U) == 0)
			return table[position];
	}

	/* Succeeded: every register of the table is taken. */
	return CG_REG_NONE;
}

/* Tells whether a CG_REG_NONE-terminated list holds a register. */
static int
i386_asm_list_has(
	const cg_reg *list,
	cg_reg reg)
{
	unsigned position;

	/* Looks at every entry up to the terminator. */
	for (position = 0;
	     list[position] != CG_REG_NONE;
	     position++) {
		if (list[position] == reg)
			return 1;
	}

	/* Succeeded: the register is not in the list. */
	return 0;
}

/* Adds a register to the end of a CG_REG_NONE-terminated list unless it is already there. */
static void
i386_asm_add(
	cg_reg *list,
	cg_reg reg)
{
	unsigned count;

	/* Finds the end, and stops when the register is there already. */
	for (count = 0;
	     list[count] != CG_REG_NONE;
	     count++) {
		if (list[count] == reg)
			return;
	}

	if (count >= CG_ASM_MAX_REGS)
		zc_internal_error(__FILE__, __LINE__, "asm statement names too many registers");

	/* Appends it; the list stays terminated because the arena is zero-filled. */
	list[count] = reg;
	list[count + 1] = CG_REG_NONE;
}

/* Tells whether a statement puts an operand in ebx or destroys it: 1 or 0. */
static int
i386_asm_names_ebx(
	const struct ir_asm *description,
	const cg_reg *place)
{
	unsigned number;

	for (number = 0;
	     number < description->operand_count;
	     number++) {
		if (place[number] == I386_EBX)
			return 1;
	}

	for (number = 0;
	     number < description->clobber_count;
	     number++) {
		if (i386_asm_clobber_register(description->clobbers[number]) == I386_EBX)
			return 1;
	}

	/* Succeeded: ebx is left alone. */
	return 0;
}

/* Tells whether the template of an extended statement writes operand number with the modifier b: 1 or 0. */
static int
i386_asm_byte_of(
	const char *text,
	unsigned number)
{
	size_t position;
	unsigned long value;
	char modifier;

	position = 0;
	while (text[position] != '\0') {
		/* Any character but '%' names nothing. */
		if (text[position] != '%') {
			position++;
			continue;
		}

		/* "%%" is one '%'. */
		position++;
		if (text[position] == '%') {
			position++;
			continue;
		}

		/* An optional modifier and the operand number follow. */
		modifier = '\0';
		if (text[position] == 'k' || text[position] == 'w' || text[position] == 'b' || text[position] == 'h' || text[position] == 'c') {
			modifier = text[position];
			position++;
		}

		value = 0;
		while (text[position] >= '0' && text[position] <= '9') {
			value = value * 10 + (unsigned long)(text[position] - '0');
			position++;
		}

		if ((modifier == 'b' || modifier == 'h') && value == number)
			return 1;
	}

	/* Succeeded: no byte of the operand is written. */
	return 0;
}

/* Tells whether an operand needs one of eax/ebx/ecx/edx (constraint Q, 1-byte operand, or %b/%h modifier): 1 or 0. */
static int
i386_asm_needs_byte(
	const struct ir_asm *description,
	unsigned number)
{
	unsigned other;

	if (description->operands[number].letter == 'Q')
		return 1;

	if (description->operands[number].letter != 'm' && ir_type_size(description->operands[number].type) == 1)
		return 1;

	if ((description->flags & IR_ASM_BASIC) == 0 && i386_asm_byte_of(description->text, number))
		return 1;

	/* A matching input sharing this output's register may also use %b or %h. */
	if (number < description->output_count && (description->flags & IR_ASM_BASIC) == 0) {
		for (other = description->output_count;
		     other < description->operand_count;
		     other++) {
			if (description->operands[other].letter == (char)('0' + number) &&
			    i386_asm_byte_of(description->text, other))
				return 1;
		}
	}

	/* Succeeded: only the whole register or more is used. */
	return 0;
}

/*
 * Chooses the physical register of every operand of an inline assembly
 * statement into place, in the order the x86_64 lowering uses: the
 * registers of the clobbers and the lettered operands are taken first, then
 * the outputs, the matching inputs and the other inputs take the first
 * allocatable register that no operand and no clobber uses.  Returns 0, or
 * -1 after a diagnostic: no register is left, a register operand is wider
 * than a register, a byte is asked of esi or edi, or position-independent
 * code would lose ebx.
 */
static int
i386_asm_choose_registers(
	struct i386_isel *isel,
	const struct ir_inst *inst,
	cg_reg *place)
{
	const struct ir_asm *description;
	const struct ir_asm_operand *operand;
	const cg_reg *table;
	uint64_t clobber_set;
	uint64_t output_set;
	uint64_t input_set;
	uint64_t chosen_set;
	cg_reg reg;
	unsigned number;
	unsigned pass;
	int needs_byte;

	description = inst->inline_asm;
	table = i386_gpr_allocatable;
	if (isel->pic)
		table = i386_gpr_allocatable_pic;

	/* The registers the statement destroys. */
	clobber_set = 0;
	for (number = 0;
	     number < description->clobber_count;
	     number++) {
		reg = i386_asm_clobber_register(description->clobbers[number]);
		if (reg == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "asm clobber that names no register");

		clobber_set |= (uint64_t)1 << reg;
	}

	/* The operands whose letter or register variable names a register; a register holds at most 4 bytes. */
	output_set = 0;
	input_set = 0;
	for (number = 0;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		place[number] = CG_REG_NONE;
		if (operand->letter == 'm' || operand->letter == 'i' || operand->letter == 'n')
			continue;

		if (ir_type_size(operand->type) > I386_WORD) {
			zc_error(isel->diag, &inst->loc, "%s: asm operand %u has %u bytes, more than a register of i386 holds", isel->out->name, number, ir_type_size(operand->type));
			return -1;
		}

		place[number] = i386_asm_fixed_register(operand->letter);
		if (operand->reg != NULL) {
			reg = i386_asm_clobber_register(operand->reg);
			if (reg == CG_REG_NONE)
				zc_internal_error(__FILE__, __LINE__, "asm operand in a register that names no register");

			place[number] = reg;
		}

		if (place[number] == CG_REG_NONE)
			continue;

		if (number < description->output_count)
			output_set |= (uint64_t)1 << place[number];
		else
			input_set |= (uint64_t)1 << place[number];
	}

	/* The outputs that may be in any register (or a/b/c/d for Q) take one that nothing else is using; byte-needing operands go first so plain 'r' does not exhaust a..d. */
	for (pass = 0;
	     pass < 2;
	     pass++) {
		for (number = 0;
		     number < description->output_count;
		     number++) {
			operand = &description->operands[number];
			if ((operand->letter != 'r' && operand->letter != 'Q') || place[number] != CG_REG_NONE)
				continue;

			needs_byte = i386_asm_needs_byte(description, number);
			if ((pass == 0 && needs_byte == 0) || (pass != 0 && needs_byte != 0))
				continue;

			reg = i386_asm_first_free(table, clobber_set | output_set | input_set);
			if (reg == CG_REG_NONE && !needs_byte)
				reg = i386_asm_first_free(i386_asm_extra, clobber_set | output_set | input_set);

			if (reg == CG_REG_NONE) {
				zc_error(isel->diag, &inst->loc, "%s: no register is left for asm operand %u", isel->out->name, number);
				return -1;
			}

			place[number] = reg;
			output_set |= (uint64_t)1 << reg;
		}
	}

	/* An input that matches an output is in the register of that output. */
	for (number = description->output_count;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->letter < '0' || operand->letter > '9')
			continue;

		place[number] = place[operand->letter - '0'];
		input_set |= (uint64_t)1 << place[number];
	}

	/* The other inputs and the memory operands take a register that no output, no fixed or matching input and no clobber uses, again byte-needing operands first. */
	chosen_set = 0;
	for (pass = 0;
	     pass < 2;
	     pass++) {
		for (number = 0;
		     number < description->operand_count;
		     number++) {
			operand = &description->operands[number];
			if (place[number] != CG_REG_NONE)
				continue;

			if (operand->letter != 'r' && operand->letter != 'Q' && operand->letter != 'm')
				continue;

			needs_byte = 0;
			if (operand->letter != 'm')
				needs_byte = i386_asm_needs_byte(description, number);

			if ((pass == 0 && needs_byte == 0) || (pass != 0 && needs_byte != 0))
				continue;

			reg = i386_asm_first_free(table, clobber_set | output_set | input_set | chosen_set);
			if (reg == CG_REG_NONE && !needs_byte)
				reg = i386_asm_first_free(i386_asm_extra, clobber_set | output_set | input_set | chosen_set);

			if (reg == CG_REG_NONE) {
				zc_error(isel->diag, &inst->loc, "%s: no register is left for asm operand %u", isel->out->name, number);
				return -1;
			}

			place[number] = reg;
			chosen_set |= (uint64_t)1 << reg;
		}
	}

	/* esi and edi have no byte form. */
	for (number = 0;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->letter == 'm' || (place[number] != I386_ESI && place[number] != I386_EDI))
			continue;

		if (i386_asm_needs_byte(description, number)) {
			zc_error(isel->diag, &inst->loc, "%s: asm operand %u is a byte in %s, which has no byte form", isel->out->name, number, i386_register_name(place[number], 4));
			return -1;
		}
	}

	/* Position-independent code keeps the global offset table pointer in ebx all through the function. */
	if (isel->pic && i386_asm_names_ebx(description, place)) {
		zc_error(isel->diag, &inst->loc, "%s: an asm statement that uses ebx is not supported in position-independent code, where ebx holds the global offset table pointer", isel->out->name);
		return -1;
	}

	/* Succeeded: every operand that needs a register has one. */
	return 0;
}

/*
 * Lowers an inline assembly statement: the inputs are put into their
 * registers, one I386_ASM instruction stands for the text, and the outputs
 * are copied into new registers and stored.  Like a call, the values are
 * all evaluated before any fixed register is written.
 *
 * esi is the first scratch register of spill code: a move from a spilled
 * register reloads it through esi.  So the input that goes to esi is written
 * last, and the output in esi is copied out first.
 */
static void
i386_lower_asm(
	struct i386_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_asm *description;
	const struct ir_asm_operand *operand;
	struct cg_asm *result;
	struct cg_asm_operand *placed;
	struct cg_inst *machine;
	struct cg_operand destination;
	struct cg_operand values[IR_ASM_MAX_OPERANDS];
	cg_reg place[IR_ASM_MAX_OPERANDS];
	cg_reg copies[IR_ASM_MAX_OPERANDS];
	uint64_t clobber_set;
	uint64_t saved;
	cg_reg reg;
	unsigned size;
	unsigned number;
	unsigned pass;
	int status;

	description = inst->inline_asm;

	/* Decides every register first, so that nothing is written when none is left. */
	status = i386_asm_choose_registers(isel, inst, place);
	if (status != 0)
		return;

	/* Evaluates every input, and the address of every memory operand, before a fixed register is written. */
	for (number = 0;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		values[number] = cg_opd_none();
		if (operand->letter == 'i' || operand->letter == 'n')
			continue;

		if (operand->letter == 'm') {
			values[number] = i386_value(isel, &operand->value, IR_I32);
			continue;
		}

		if (number < description->output_count)
			continue;

		values[number] = i386_value(isel, &operand->value, operand->type);
	}

	/* Puts the inputs and the addresses of the memory operands in their registers, the one in esi last. */
	for (pass = 0;
	     pass < 2;
	     pass++) {
		for (number = 0;
		     number < description->operand_count;
		     number++) {
			if (values[number].kind == CG_OPD_NONE)
				continue;

			if ((place[number] == I386_ESI) != (pass == 1))
				continue;

			i386_emit2(isel, I386_MOV, cg_opd_reg(place[number], 4), values[number]);
		}
	}

	/* Describes the statement for allocation and emission. */
	result = zc_arena_alloc(isel->arena, sizeof(*result), 8);
	result->text = description->text;
	result->is_basic = (description->flags & IR_ASM_BASIC) != 0;
	result->operand_count = description->operand_count;
	placed = NULL;
	if (description->operand_count > 0)
		placed = zc_arena_alloc(isel->arena, (size_t)description->operand_count * sizeof(*placed), 8);

	result->operands = placed;
	for (number = 0;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		size = ir_type_size(operand->type);
		if (operand->letter == 'm') {
			placed[number].kind = CG_ASM_MEM;
			placed[number].reg = place[number];
			placed[number].size = I386_WORD;
		} else if (operand->letter == 'i' || operand->letter == 'n') {
			placed[number].kind = CG_ASM_IMM;
			placed[number].imm = i386_sign_extend(operand->value.u.imm, size);
		} else {
			placed[number].kind = CG_ASM_REG;
			placed[number].reg = place[number];
			placed[number].size = size;
		}
	}

	/* What the statement reads: the registers of the inputs and the addresses of the memory operands. */
	for (number = 0;
	     number < description->operand_count;
	     number++) {
		if (placed[number].kind == CG_ASM_MEM)
			i386_asm_add(result->uses, placed[number].reg);
		else if (placed[number].kind == CG_ASM_REG && number >= description->output_count)
			i386_asm_add(result->uses, placed[number].reg);
	}

	/* What it writes: the registers of the outputs. */
	for (number = 0;
	     number < description->output_count;
	     number++) {
		if (placed[number].kind == CG_ASM_REG)
			i386_asm_add(result->defs, placed[number].reg);
	}

	/* What it destroys, by register number. */
	clobber_set = 0;
	for (number = 0;
	     number < description->clobber_count;
	     number++)
		clobber_set |= (uint64_t)1 << i386_asm_clobber_register(description->clobbers[number]);

	for (reg = I386_EAX;
	     reg <= I386_EDI;
	     reg++) {
		if (((clobber_set >> reg) & 1U) != 0)
			i386_asm_add(result->clobbers, reg);
	}

	machine = i386_append(isel, I386_ASM, 0);
	machine->inline_asm = result;

	/* Copies the outputs out of their registers, the one in esi first, before anything can reload through it. */
	for (pass = 0;
	     pass < 2;
	     pass++) {
		for (number = 0;
		     number < description->output_count;
		     number++) {
			if (placed[number].kind != CG_ASM_REG)
				continue;

			if ((place[number] == I386_ESI) != (pass == 0))
				continue;

			copies[number] = i386_new_register(isel);
			i386_emit2(isel, I386_MOV, cg_opd_reg(copies[number], 4), cg_opd_reg(place[number], 4));
		}
	}

	/* Stores each output from its copy. */
	for (number = 0;
	     number < description->output_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->letter == 'm')
			continue;

		size = ir_type_size(operand->type);
		destination = i386_address(isel, &operand->value, 0, size);
		if (size == 1)
			i386_store_byte(isel, &destination, cg_opd_reg(copies[number], 4));
		else
			i386_emit2(isel, I386_MOV, destination, cg_opd_reg(copies[number], size));
	}

	/* Allocation does not count a fixed register as used, so the callee-saved registers the statement writes or destroys are recorded here for the prologue. */
	saved = i386_classes[I386_CLASS_GPR].callee_saved;
	for (reg = I386_EAX;
	     reg <= I386_EDI;
	     reg++) {
		if (((saved >> reg) & 1U) == 0)
			continue;

		if (!i386_asm_list_has(result->uses, reg) && !i386_asm_list_has(result->defs, reg) && !i386_asm_list_has(result->clobbers, reg))
			continue;

		isel->out->used_callee_saved |= (uint64_t)1 << reg;
	}
}
