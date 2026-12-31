/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for the 32-bit PowerPC: IR into MIR over virtual
 * registers, over the selection core the two PowerPC targets share.
 *
 * A 64-bit integer lives in two virtual registers (the high word and the low
 * word) and is added, subtracted and negated through the carry bit of the
 * fixed-point exception register.  Floating-point values live in the
 * floating-point registers.  This file also holds the frame of an allocated
 * function and the spill code, since the frame of this CPU is its own.
 *
 * The parameters are read from r3 to r10, f1 to f8 and the caller's parameter
 * area, which is reached through the back chain (the word at 0(r1)), so the
 * size of the frame does not matter to the entry.  The arguments of a call
 * are written to the same registers and to 8(r1) and above.
 *
 * Position-independent code (the small model of [PPC32ABI] 5.2.5.2) keeps the
 * start of the global offset table in r30, which a function that needs it makes
 * as its first instruction (GOT_BASE).  A symbol with internal linkage is at a
 * distance from the code that the link knows, so its address is made from the
 * place (PCREL_ADDR); any other symbol's address is read from its slot of the
 * table (lwz rt, name@got(r30)), and a call to a name another module may
 * replace is written name@plt, whose stub reads the table through r30.  The
 * thread-local models that read the table (initial-exec for a symbol of
 * another module, and general-dynamic) are made from r30 the same way.
 *
 * A comparison of 64-bit values that decides by the high words and then by the
 * low ones adds blocks of its own, and so does the fetch of a variable
 * argument.
 *
 * The halves of a 64-bit value are given to the shared core as 32-bit IR
 * instructions over a few extra IR registers (stand-ins) that are bound, for
 * the call, to the machine registers of the halves, so that the core picks the
 * immediate forms and the displacements for them.
 *
 * The register classes are the general registers (a spilled value is one
 * word) and the floating-point registers (a spilled value is a doubleword).
 * r0 is never allocated: it reads as zero in the base of an address and the
 * prologue and the constants use it.  r1 is the stack pointer, r2 the thread
 * pointer and r13 the small data pointer; none of them is allocated.  r31 is
 * kept as the frame base of a function that allocates stack dynamically, so
 * it is never allocated either, and position-independent code keeps r30 for
 * the global offset table pointer.  r11 and r12 are the spill scratch
 * registers of the general class, f0 and f13 those of the floating class.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/*
 * The general registers allocation may use in code that does not reserve r30, in preference order:
 * the caller-saved argument registers first so that a leaf function saves nothing, then the callee-saved ones.
 */
static const cg_reg p32_gpr_allocatable[] = {
	PPC_R3, PPC_R4, PPC_R5, PPC_R6, PPC_R7, PPC_R8, PPC_R9, PPC_R10,
	PPC_R14, PPC_R15, PPC_R16, PPC_R17, PPC_R18, PPC_R19, PPC_R20, PPC_R21,
	PPC_R22, PPC_R23, PPC_R24, PPC_R25, PPC_R26, PPC_R27, PPC_R28, PPC_R29,
	PPC_R30,
	CG_REG_NONE
};

/*
 * The general registers of position-independent code: the same without r30, which holds the global offset table pointer.
 */
static const cg_reg p32_gpr_allocatable_pic[] = {
	PPC_R3, PPC_R4, PPC_R5, PPC_R6, PPC_R7, PPC_R8, PPC_R9, PPC_R10,
	PPC_R14, PPC_R15, PPC_R16, PPC_R17, PPC_R18, PPC_R19, PPC_R20, PPC_R21,
	PPC_R22, PPC_R23, PPC_R24, PPC_R25, PPC_R26, PPC_R27, PPC_R28, PPC_R29,
	CG_REG_NONE
};

/*
 * The two general registers reserved for spill reloads: the scratch registers of the calling convention.
 */
static const cg_reg p32_gpr_scratch[] = {
	PPC_R11, PPC_R12, CG_REG_NONE
};

/*
 * The floating-point registers allocation may use.
 * f0 and f13 are the spill scratch registers; f1 to f8 carry arguments.
 */
static const cg_reg p32_fpr_allocatable[] = {
	PPC_F1, PPC_F2, PPC_F3, PPC_F4, PPC_F5, PPC_F6, PPC_F7, PPC_F8,
	PPC_F9, PPC_F10, PPC_F11, PPC_F12,
	PPC_F14, PPC_F15, PPC_F16, PPC_F17, PPC_F18, PPC_F19, PPC_F20, PPC_F21,
	PPC_F22, PPC_F23, PPC_F24, PPC_F25, PPC_F26, PPC_F27, PPC_F28, PPC_F29,
	PPC_F30, PPC_F31,
	CG_REG_NONE
};

/*
 * The two floating-point registers reserved for spill reloads.
 */
static const cg_reg p32_fpr_scratch[] = {
	PPC_F0, PPC_F13, CG_REG_NONE
};

/*
 * The register classes of code that does not reserve r30.
 *
 * Values referenced: [PPCABI] 3 "Registers" (r14 to r31 and f14 to f31 belong to the caller; r0,
 * r11, r12, f0 and f9 to f13 are volatile scratch registers).
 */
static const struct cg_reg_class p32_classes[2] = {
	{ "gpr", 4, p32_gpr_allocatable, p32_gpr_scratch, PPC_GPR_CALLEE_SAVED },
	{ "fpr", 8, p32_fpr_allocatable, p32_fpr_scratch, PPC_FPR_CALLEE_SAVED }
};

/*
 * The register classes of position-independent code: the same, without r30 to allocate.
 */
static const struct cg_reg_class p32_classes_pic[2] = {
	{ "gpr", 4, p32_gpr_allocatable_pic, p32_gpr_scratch, PPC_GPR_CALLEE_SAVED },
	{ "fpr", 8, p32_fpr_allocatable, p32_fpr_scratch, PPC_FPR_CALLEE_SAVED }
};

/*
 * The code generator of the 32-bit PowerPC for code that does not need the global offset table.
 */
const struct cg_target_ops p32_cg_target_ops = {
	&zc_target_ppc32,
	2,
	p32_classes,
	p32_lower_function,
	ppc_operand_info,
	ppc_successors,
	p32_spill_code,
	p32_finish_frame,
	ppc_emit_body,
	ppc_register_name,
	NULL,
	NULL
};

/*
 * The code generator of the 32-bit PowerPC for position-independent code, which keeps r30 for the global offset table pointer.
 */
const struct cg_target_ops p32_cg_target_ops_pic = {
	&zc_target_ppc32,
	2,
	p32_classes_pic,
	p32_lower_function,
	ppc_operand_info,
	ppc_successors,
	p32_spill_code,
	p32_finish_frame,
	ppc_emit_body,
	ppc_register_name,
	NULL,
	NULL
};


/*
 * How many IR registers past the function's own the lowering uses as stand-ins.
 *
 * The shared core reads its operands as IR instructions whose registers it
 * looks up in the register map.  A 64-bit value is two machine registers and
 * a half of it is no IR register, so the lowering of a half calls the core
 * with an IR instruction of 32 bits whose operands are stand-in registers
 * bound, for the moment, to the machine registers of the halves.
 */
#define P32_SPARE_COUNT			5U

/* The stand-in that holds the result of a core call. */
#define P32_SPARE_RESULT		0U

/* The stand-ins that hold the first and the second operand of a core call. */
#define P32_SPARE_FIRST			1U
#define P32_SPARE_SECOND		2U

/* The stand-in that holds the address a core call writes to, or a frame slot when bound to one. */
#define P32_SPARE_DEST_ADDRESS		3U

/* The stand-in that holds the address a core call reads from. */
#define P32_SPARE_SOURCE_ADDRESS	4U

/* The size of the save area for the argument registers (r3 to r10 and f1 to f8), and where the floating ones start in it. */
#define P32_SAVE_AREA_SIZE		96U
#define P32_SAVE_AREA_FPR_OFFSET	32U

/* The bytes at the start of the caller's parameter area that belong to the linkage: the back chain and the saved link register. */
#define P32_LINKAGE_BYTES		8U

/* The number of general argument registers, and the number of floating ones. */
#define P32_GPR_ARGUMENTS		8U
#define P32_FPR_ARGUMENTS		8U

/* The range of a signed 16-bit displacement. */
#define P32_DISP_MIN			(-32768)
#define P32_DISP_MAX			32767

/* Where a function that calls another saves the link register: in the header of its caller's frame. */
#define P32_LR_SAVE_OFFSET		4

/* The most callee-saved registers a function saves: r14 to r31 and f14 to f31. */
#define P32_SAVED_LIMIT			36U

/* The largest frame the prologue builds with one store-with-update: a multiple of 16 that the signed 16-bit displacement reaches. */
#define P32_FRAME_SMALL			32752U

/* The largest frame size and displacement the frame layout supports: each is made of a high and a low half of 16 bits. */
#define P32_FRAME_LIMIT			0x70000000UL

/*
 * What the frame of an allocated function holds, found by reading the function.
 */
struct p32_frame {
	cg_reg saved[P32_SAVED_LIMIT];		/* the callee-saved registers to save: floating ones first, each in register order, then general ones */
	uint64_t save_offset[P32_SAVED_LIMIT];	/* where each is saved, from the bottom of the frame */
	unsigned saved_count;
	int has_calls;				/* the function calls another, so it saves the link register */
	int uses_frame_pointer;			/* r1 moves (dynamic allocation), so slots are addressed from r31 */
	int reads_stack_pointer;		/* an instruction reads memory through r1, as the entry does to find the caller's frame */
	uint64_t outgoing;			/* the bytes at the bottom: the header and the largest parameter area of a call, a multiple of 16 */
	uint64_t size;				/* the bytes the prologue takes from r1, a multiple of 16, or 0 when there is no frame */
	cg_reg base;				/* the register the slots are addressed from */
};

/*
 * The state of lowering one function for the 32-bit CPU: what the shared core
 * keeps, then what only this CPU needs.  The core gets a pointer to the first
 * member and the hooks cast it back.
 */
struct p32_isel {
	struct ppc_isel base;
	ir_vreg spare_base;		/* the first stand-in register */
	uint32_t ir_slot_count;		/* the function's own slots; the slot of the aggregate argument being copied follows */
	int32_t save_slot;		/* the slot that holds r3..r10 and f1..f8 of a variable argument function, or -1 */
	cg_reg entry_base;		/* the caller's stack pointer read at the entry of a variable argument function that moves r1, or CG_REG_NONE */
	struct ir_inst folded_slot;	/* the stand-in for a slot address bound to the destination stand-in */
};

/*
 * A value of 64 bits as an operand: the two registers of a register, or the
 * bits of a constant.
 */
struct p32_wide {
	int is_constant;
	uint64_t value;
	cg_reg low;
	cg_reg high;
};

/*
 * What one argument of a call is, made ready before any argument register is
 * written: the register of a word or a floating value, the two of a 64-bit
 * value (the high word first) or the address of the copy of an aggregate.
 */
struct p32_argument_value {
	cg_reg first;
	cg_reg second;
};

static int p32_is_pair(enum ir_type type);
static void p32_symbol_address(struct ppc_isel *isel, cg_reg dest, uint32_t symbol, int64_t offset);
static void p32_lower_tls_address(struct ppc_isel *isel, cg_reg dest, uint32_t symbol, int64_t offset);
static int p32_symbol_is_bound_here(const struct ir_module *module, uint32_t symbol);
static int p32_operand_needs_got(const struct cg_operand *operand);
static void p32_insert_got_base(struct cg_func *func);
static struct p32_isel *p32_state(struct ppc_isel *isel);
static struct cg_inst *p32_append(struct ppc_isel *isel, uint32_t opcode, unsigned operand_count);
static void p32_emit0(struct ppc_isel *isel, uint32_t opcode);
static void p32_emit1(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first);
static void p32_emit2(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
static void p32_emit3(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third);
static void p32_emit4(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third, struct cg_operand fourth);
static struct cg_operand p32_reg(cg_reg reg);
static struct cg_operand p32_imm(int64_t value);
static cg_reg p32_new_gpr(struct ppc_isel *isel);
static uint32_t p32_new_block(struct ppc_isel *isel);
static uint32_t p32_ir_block(const struct ppc_isel *isel, uint32_t block);
static int64_t p32_sext32(uint32_t value);
static void p32_move(struct ppc_isel *isel, cg_reg dest, cg_reg source);
static struct cg_operand p32_stack_memory(struct ppc_isel *isel, cg_reg base, int64_t offset, unsigned size);
static void p32_load_small(struct ppc_isel *isel, cg_reg dest, int64_t value);
static void p32_add_constant(struct ppc_isel *isel, cg_reg dest, cg_reg source, int64_t value);
static void p32_branch(struct ppc_isel *isel, enum ppc_cond condition, uint32_t block);
static void p32_jump(struct ppc_isel *isel, uint32_t block);
static cg_reg p32_value(struct ppc_isel *isel, const struct ir_operand *operand);
static struct cg_pair p32_pair_source(struct ppc_isel *isel, const struct ir_operand *operand);
static struct ir_operand p32_bind(struct p32_isel *state, unsigned which, cg_reg reg);
static struct ir_operand p32_bind_slot(struct p32_isel *state, uint32_t slot);
static struct ir_operand p32_half(struct p32_isel *state, unsigned which, const struct ir_operand *source, int high);
static struct ir_operand p32_address_operand(struct p32_isel *state, const struct ir_operand *address);
static void p32_run_word(struct p32_isel *state, enum ir_op op, enum ir_type type, cg_reg result, const struct ir_operand *first, const struct ir_operand *second);
static void p32_run_convert(struct p32_isel *state, enum ir_op op, enum ir_type from_type, cg_reg result, const struct ir_operand *source);
static void p32_run_constant(struct p32_isel *state, cg_reg result, uint32_t value);
static void p32_run_memory(struct p32_isel *state, enum ir_op op, enum ir_type type, cg_reg value, const struct ir_operand *address, int64_t offset, const struct ir_operand *stored);
static void p32_run_block_copy(struct p32_isel *state, const struct ir_operand *destination, const struct ir_operand *source, uint64_t size, unsigned align);
static void p32_count_uses(struct p32_isel *state);
static void p32_note_use(unsigned *use_count, const struct ir_operand *operand);
static void p32_map_registers(struct p32_isel *state);
static void p32_lower_entry(struct p32_isel *state);
static void p32_lower_block(struct p32_isel *state, const struct ir_block *block);
static void p32_lower_inst(struct p32_isel *state, const struct ir_inst *inst);
static int p32_pair_branch_fused(const struct p32_isel *state, const struct ir_inst *inst, const struct ir_inst *next);
static int p32_compare_fused(const struct p32_isel *state, const struct ir_inst *inst, const struct ir_inst *next);
static void p32_lower_copy(struct p32_isel *state, const struct ir_inst *inst);
static void p32_lower_slot_address(struct p32_isel *state, const struct ir_inst *inst);
static void p32_lower_return(struct p32_isel *state, const struct ir_inst *inst);
static void p32_lower_aggregate_return(struct p32_isel *state, const struct ir_inst *inst);
static void p32_lower_switch(struct p32_isel *state, const struct ir_inst *inst);
static void p32_lower_pair_switch(struct p32_isel *state, const struct ir_inst *inst);
static void p32_pair_add_sub(struct ppc_isel *isel, const struct ir_inst *inst);
static void p32_pair_negate(struct ppc_isel *isel, const struct ir_inst *inst);
static void p32_pair_logic(struct ppc_isel *isel, const struct ir_inst *inst);
static void p32_pair_shift(struct ppc_isel *isel, const struct ir_inst *inst);
static void p32_pair_extend(struct ppc_isel *isel, const struct ir_inst *inst);
static void p32_pair_truncate(struct ppc_isel *isel, const struct ir_inst *inst);
static void p32_pair_copy(struct ppc_isel *isel, const struct ir_inst *inst);
static void p32_pair_constant(struct ppc_isel *isel, const struct ir_inst *inst);
static void p32_pair_memory(struct ppc_isel *isel, const struct ir_inst *inst);
static struct p32_wide p32_wide_of(struct ppc_isel *isel, const struct ir_operand *operand);
static void p32_wide_materialize(struct ppc_isel *isel, struct p32_wide *wide);
static cg_reg p32_pair_difference(struct ppc_isel *isel, struct p32_wide *left, const struct p32_wide *right);
static void p32_compare_half(struct ppc_isel *isel, cg_reg value, const struct p32_wide *other, int high, int is_signed);
static void p32_compare_branch(struct ppc_isel *isel, enum ir_cond condition, const struct ir_operand *first, const struct ir_operand *second, uint32_t true_block, uint32_t false_block);
static void p32_pair_compare_value(struct ppc_isel *isel, const struct ir_inst *inst);
static unsigned p32_piece_size(unsigned position, unsigned count, unsigned align);
static cg_reg p32_load_packed(struct p32_isel *state, const struct ir_operand *address, int64_t offset, unsigned count, unsigned align);
static void p32_store_packed(struct p32_isel *state, const struct ir_operand *address, int64_t offset, cg_reg word, unsigned count, unsigned align);
static cg_reg p32_extend_narrow(struct ppc_isel *isel, cg_reg source, enum ir_type type, enum ir_ext ext);
static void p32_prepare_argument(struct p32_isel *state, const struct ir_call_arg *arg, struct p32_argument_value *value);
static void p32_place_argument(struct ppc_isel *isel, const struct ir_call_arg *arg, const struct p32_arg_loc *loc, const struct p32_argument_value *value, int *defined);
static void p32_take_call_result(struct p32_isel *state, const struct ir_inst *inst, const struct p32_call_layout *layout, cg_reg result_address);
static void p32_lower_vastart(struct p32_isel *state, const struct ir_inst *inst);
static void p32_lower_vaarg(struct p32_isel *state, const struct ir_inst *inst);
static void p32_vaarg_word(struct p32_isel *state, cg_reg list, cg_reg address, uint32_t join);
static void p32_vaarg_pair(struct p32_isel *state, cg_reg list, cg_reg address, uint32_t join);
static void p32_vaarg_float(struct p32_isel *state, cg_reg list, cg_reg address, uint32_t join);
static void p32_lower_unsupported(struct p32_isel *state, const struct ir_inst *inst);
static void p32_frame_scan(const struct cg_func *func, struct p32_frame *frame, uint64_t *area_need, int *has_slots);
static void p32_frame_note_register(uint64_t *named, cg_reg reg);
static void p32_frame_fix_displacements(struct cg_func *func);
static uint32_t p32_frame_put(struct cg_block *block, uint32_t position, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third);
static uint32_t p32_frame_put_save(struct cg_block *block, uint32_t position, cg_reg reg, cg_reg base, int64_t disp, int is_load);
static void p32_frame_insert_prologue(struct cg_func *func, const struct p32_frame *frame);
static uint32_t p32_frame_insert_epilogue(struct cg_block *block, uint32_t position, const struct p32_frame *frame);
static int64_t p32_displacement_high(int64_t displacement);
static int p32_displacement_fits(int64_t displacement);
static void p32_lower_alloca(struct p32_isel *state, const struct ir_inst *inst);
static void p32_lower_stacksave(struct p32_isel *state, const struct ir_inst *inst);
static void p32_lower_stackrestore(struct p32_isel *state, const struct ir_inst *inst);

/*
 * Lowers one IR function into MIR with virtual registers.
 *
 * The entry block is block 0, which copies the parameters out of the places
 * the calling convention put them and jumps to block 1; IR block n is block
 * n + 1.  The blocks the lowering adds (the arms of a 64-bit comparison, of a
 * variable argument fetch and of a switch chain) follow the IR blocks.
 */
int
p32_lower_function(
	struct cg_func *out,
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
{
	struct p32_isel state;
	struct ppc_isel *isel;
	unsigned long errors_before;
	uint32_t block_count;
	uint32_t block_number;

	/* Starts the state of this function with the output, the module and no maps yet. */
	memset(&state, 0, sizeof(state));
	isel = &state.base;
	isel->out = out;
	isel->module = module;
	isel->func = func;
	isel->diag = diag;
	isel->arena = out->arena;
	isel->variant.word = 4;
	isel->variant.target = &zc_target_ppc32;
	isel->pic = module->pic;
	isel->hidden_return = CG_REG_NONE;
	isel->is_variadic = func->variadic;
	isel->symbol_address = p32_symbol_address;
	state.save_slot = -1;
	state.entry_base = CG_REG_NONE;
	errors_before = diag->error_count;

	/* Counts the uses of each register, then gives every register and slot its machine form. */
	p32_count_uses(&state);
	p32_map_registers(&state);

	/* Creates the entry block and then one block for each IR block, so that IR block n is block n + 1. */
	cg_block_new(out);
	isel->block_base = 1;
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		cg_block_new(out);

	/* Copies the parameters out of the places the calling convention put them. */
	isel->current = 0;
	p32_lower_entry(&state);

	/* Lowers each IR block. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		p32_lower_block(&state, ir_block_at(func, block_number));

	/* The pair map owns a vector that the arena does not. */
	cg_pair_map_free(&isel->pairs);

	/* Reports a function that had a form this lowering cannot do. */
	if (diag->error_count != errors_before)
		return -1;

	/* A function that reaches a symbol through the table, or calls through the procedure linkage table, makes the table's pointer first. */
	if (isel->pic)
		p32_insert_got_base(out);

	/* Succeeded: the function is in machine form with virtual registers. */
	return 0;
}

/*
 * Lowers a 64-bit integer instruction in a register pair.
 *
 * An add, a subtract and a negate are a carry chain over the two words, the
 * logic works on the halves, a shift by a constant moves bits between the
 * halves, a comparison compares the high words and then the low ones (in
 * blocks of its own), and an extension or a truncation makes or drops the high
 * word.  A comparison whose result a conditional branch reads is lowered with
 * that branch by the function lowering, not here.
 */
void
p32_isel_pair(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	/* Lowers the instruction by its operation. */
	switch (inst->op) {
	case IR_ADD:
	case IR_SUB:
		p32_pair_add_sub(isel, inst);
		break;

	case IR_NEG:
		p32_pair_negate(isel, inst);
		break;

	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_NOT:
		p32_pair_logic(isel, inst);
		break;

	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
		p32_pair_shift(isel, inst);
		break;

	case IR_ICMP:
		p32_pair_compare_value(isel, inst);
		break;

	case IR_SEXT:
	case IR_ZEXT:
		p32_pair_extend(isel, inst);
		break;

	case IR_TRUNC:
		p32_pair_truncate(isel, inst);
		break;

	case IR_COPY:
		p32_pair_copy(isel, inst);
		break;

	case IR_CONST:
		p32_pair_constant(isel, inst);
		break;

	case IR_LOAD:
	case IR_STORE:
		p32_pair_memory(isel, inst);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operation that is not a 64-bit integer operation");
		break;
	}
}

/*
 * Lowers a call: the argument registers, the variable-argument mark in cr1, the branch and the result.
 *
 * The arguments are placed by the calling convention: words in r3 to r10 (a
 * 64-bit value in an odd and the even register after it), floating values in
 * f1 to f8, and the rest at 8(r1) and above.  An aggregate is copied to a
 * slot of the caller and its address passed.  The registers of the argument
 * range that carry nothing are written with 0, so that the call reads only
 * registers that hold a value.
 */
void
p32_isel_call(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct p32_isel *state;
	const struct ir_call *call;
	struct p32_call_layout layout;
	struct p32_argument_value *values;
	enum ir_type *types;
	const struct ir_agg **aggs;
	cg_reg hidden_address;
	cg_reg result_address;
	cg_reg callee;
	struct cg_inst *branch;
	uint32_t symbol;
	unsigned count;
	unsigned number;
	uint64_t packed;
	int defined[P32_GPR_ARGUMENTS];

	state = p32_state(isel);
	call = inst->call;
	count = call->arg_count;
	hidden_address = CG_REG_NONE;
	result_address = CG_REG_NONE;
	callee = CG_REG_NONE;

	/* The arrays the layout reads, one entry per argument. */
	types = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(enum ir_type), sizeof(enum ir_type));
	aggs = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(const struct ir_agg *), sizeof(const struct ir_agg *));
	values = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(struct p32_argument_value), sizeof(cg_reg));
	for (number = 0;
	     number < count;
	     number++) {
		types[number] = call->args[number].type;
		aggs[number] = call->args[number].agg;
	}

	/* Places the arguments and the result by the calling convention. */
	p32_layout_call(count, types, (const struct ir_agg *const *)aggs, call->fixed_count, call->unprototyped, call->ret_type, call->ret_agg, isel->arena, &layout);
	if (layout.param_bytes > isel->max_call_stack)
		isel->max_call_stack = layout.param_bytes;

	/* Everything the arguments need is made first, because copying an aggregate may itself call the library, which would destroy argument registers already written. */
	for (number = 0;
	     number < count;
	     number++)
		p32_prepare_argument(state, &call->args[number], &values[number]);

	/* The address of a result in memory is the first argument, and a small aggregate result is stored there after the call. */
	if (call->ret_type == IR_BLK)
		result_address = p32_value(isel, &call->ret_address);

	if (layout.ret.by_hidden_pointer)
		hidden_address = result_address;

	/* The callee is a symbol or a register the call reads. */
	if (call->callee.kind != IR_OPD_GLOBAL)
		callee = p32_value(isel, &call->callee);

	/* Writes the argument registers and the stack words. */
	memset(defined, 0, sizeof(defined));
	if (hidden_address != CG_REG_NONE) {
		p32_move(isel, PPC_R3, hidden_address);
		defined[0] = 1;
	}

	for (number = 0;
	     number < count;
	     number++)
		p32_place_argument(isel, &call->args[number], &layout.args[number], &values[number], defined);

	/* A register inside the range the call reads that no argument fills still gets a value. */
	for (number = 0;
	     number < layout.gpr_used && number < P32_GPR_ARGUMENTS;
	     number++) {
		if (!defined[number])
			p32_load_small(isel, PPC_R3 + number, 0);
	}

	/* A variable argument call and a call with no prototype say in cr6 whether a floating register carries an argument. */
	if (layout.sets_cr6 || call->variadic) {
		if (layout.fpr_used > 0)
			p32_emit0(isel, PPC_CR6_SET);
		else
			p32_emit0(isel, PPC_CR6_CLEAR);
	}

	/* The call reads the argument registers its packed operand counts. */
	packed = layout.gpr_used | (layout.fpr_used << 4) | ((uint64_t)layout.param_bytes << 8);
	if (call->callee.kind == IR_OPD_GLOBAL) {
		symbol = call->callee.u.global.symbol;
		branch = p32_append(isel, PPC_BL, 2);
		branch->op[0] = cg_opd_sym(symbol + 1, call->callee.u.global.offset, CG_REF_CALL);
		if (isel->pic && p32_symbol_is_bound_here(isel->module, symbol))
			branch->op[0].u.sym.ref = CG_REF_PCREL;

		branch->op[1] = p32_imm((int64_t)packed);
	} else {
		p32_emit1(isel, PPC_MTCTR, p32_reg(callee));
		p32_emit1(isel, PPC_BCTRL, p32_imm((int64_t)packed));
	}

	isel->out->has_calls = 1;

	/* Takes the result from where it comes back. */
	p32_take_call_result(state, inst, &layout, result_address);
}

/*
 * Lowers the address of a global symbol: the high and the low half of its address.
 */
void
p32_isel_address(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;

	/* The operand is a symbol plus an offset. */
	if (inst->a[0].kind != IR_OPD_GLOBAL)
		zc_internal_error(__FILE__, __LINE__, "address of something that is no symbol");

	result = isel->vreg_map[inst->result];
	p32_symbol_address(isel, result, inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
}

/*
 * Appends the load or store of a physical register from or to a spill slot.
 *
 * A floating-point register is spilled as a double, whatever the value in it
 * was made from, so a single survives unchanged.
 */
void
p32_spill_code(
	struct cg_func *func,
	struct zc_vec *insts,
	cg_reg reg,
	unsigned reg_class,
	int32_t slot,
	int is_load)
{
	struct cg_inst *inst;
	uint32_t load_opcode;
	uint32_t store_opcode;
	unsigned size;

	ZC_UNUSED_PARAMETER(func);

	/* The two classes differ in the instruction that moves the register and in how many bytes it takes. */
	load_opcode = PPC_LOAD;
	store_opcode = PPC_STORE;
	size = 4;
	if (reg_class == PPC_CLASS_FPR) {
		load_opcode = PPC_LFD;
		store_opcode = PPC_STFD;
		size = 8;
	}

	/* A load reads the slot into the register; a store writes the register to the slot. */
	inst = zc_vec_push(insts);
	memset(inst, 0, sizeof(*inst));
	inst->operand_count = 2;
	if (is_load) {
		inst->opcode = load_opcode;
		inst->op[0] = cg_opd_reg(reg, size);
		inst->op[1] = cg_opd_slot((uint32_t)slot, 0, size);
	} else {
		inst->opcode = store_opcode;
		inst->op[0] = cg_opd_slot((uint32_t)slot, 0, size);
		inst->op[1] = cg_opd_reg(reg, size);
	}
}

/*
 * Lays out the frame of an allocated function: slots, saves, prologue and epilogues.
 *
 * From the stack pointer upward: the header and the largest parameter area of a call
 * (the outgoing area, a multiple of 16 bytes so that a dynamic allocation above it is
 * aligned), the callee-saved registers the function uses (floating ones first, 8 bytes
 * each, then general ones, 4 bytes each), then the slots.  The frame is a multiple of 16
 * bytes.  Above it, in the caller's frame, are the link register save word and the
 * parameter area the caller gave this function, which the entry reaches through the back chain.
 *
 * A function that calls nothing, saves nothing, has no slot and never reads memory through
 * r1 has no frame.  A function that reads the word at r1 (the entry that fetches the caller's
 * stack pointer) has one even so, since only the store-with-update of the prologue puts the
 * caller's stack pointer there.  A function that moves r1 for a dynamic allocation addresses its
 * slots from r31, set to r1 after the prologue, and gives the frame back by adding its size to
 * r31 (the back chain of the old frame may have been overwritten by the allocation).  A frame
 * too large for one store-with-update is made with the size in a register.
 *
 * Values referenced: [PPCABI] 3 "The Stack Frame" (the back chain at the stack pointer, the
 * link register save word at 4 of the caller's frame, a frame size that is a multiple of 16)
 * and "Function Prologue and Epilogue".
 */
void
p32_finish_frame(
	struct cg_func *func)
{
	struct p32_frame frame;
	struct cg_block *block;
	struct cg_inst *inst;
	uint64_t area_need;
	uint64_t cursor;
	uint64_t slots_end;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned max_align;
	unsigned number;
	int has_slots;
	int frame_needed;

	/* Finds the registers to save and what the calls and the slots need. */
	memset(&frame, 0, sizeof(frame));
	p32_frame_scan(func, &frame, &area_need, &has_slots);

	/* A function with nothing to keep in memory, no call and no read through r1 needs no frame. */
	frame_needed = 0;
	if (frame.has_calls || frame.saved_count != 0 || has_slots || frame.uses_frame_pointer || frame.reads_stack_pointer)
		frame_needed = 1;

	/* Sizes the frame: the outgoing area, then the saves, then the slots, rounded up to 16 bytes. */
	frame.base = PPC_R1;
	if (frame.uses_frame_pointer)
		frame.base = PPC_R31;

	frame.outgoing = 0;
	frame.size = 0;
	if (frame_needed) {
		frame.outgoing = cg_align_up(P32_LINKAGE_BYTES + area_need, 16);
		cursor = frame.outgoing;
		for (number = 0;
		     number < frame.saved_count;
		     number++) {
			frame.save_offset[number] = cursor;
			if (frame.saved[number] >= PPC_F0)
				cursor += 8;
			else
				cursor += 4;
		}

		slots_end = cg_frame_assign(func, cursor, &max_align);
		if (max_align > 16)
			zc_internal_error(__FILE__, __LINE__, "slot aligned more than the stack");

		frame.size = cg_align_up(slots_end, 16);
		if (frame.size > P32_FRAME_LIMIT)
			zc_internal_error(__FILE__, __LINE__, "frame too large");
	}

	/* Names every slot by its base register and a displacement. */
	cg_frame_resolve_slots(func, frame.base, 0);

	/* A dynamic allocation starts above the outgoing area: the text output adds its size to r1. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode == PPC_ALLOCA_ADDR && inst->operand_count == 1) {
				inst->operand_count = 2;
				inst->op[1] = cg_opd_imm((int64_t)frame.outgoing, 8);
			}
		}
	}

	/* Adds the epilogues first, so that the prologue's insertion at the top of block 0 cannot move the returns they look for. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		inst_number = 0;
		while (inst_number < cg_inst_count(block)) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode == PPC_BLR)
				inst_number = p32_frame_insert_epilogue(block, inst_number, &frame);

			inst_number++;
		}
	}

	p32_frame_insert_prologue(func, &frame);

	/* Rewrites the accesses whose displacement an instruction cannot hold, the prologue and the epilogues included. */
	p32_frame_fix_displacements(func);

	/* The stack goes down by the whole frame, the saves in it. */
	func->frame_size = frame.size;
}

/*
 * Reads the allocated function to find what its frame must hold.
 *
 * It finds the registers to save (the callee-saved ones the allocation used, the ones
 * an instruction names, and r31 when r1 moves), whether the function calls or reads
 * through r1, how large a parameter area its calls need, and whether it has any slot.
 *
 * The packed operand of a call carries the size of its parameter area from bit 8 up.
 */
static void
p32_frame_scan(
	const struct cg_func *func,
	struct p32_frame *frame,
	uint64_t *area_need,
	int *has_slots)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	const struct cg_slot *slot;
	uint64_t named;
	uint64_t mask;
	uint64_t packed;
	uint64_t area;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t slot_number;
	unsigned position;
	unsigned reg;
	int alloca_seen;

	/* Looks at every instruction: calls and the registers it names. */
	named = 0;
	area = 0;
	alloca_seen = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);

			/* A call: its parameter area is the size in its packed operand. */
			if (inst->opcode == PPC_BL || inst->opcode == PPC_BCTRL) {
				if (inst->opcode == PPC_BL)
					packed = (uint64_t)inst->op[1].u.imm;
				else
					packed = (uint64_t)inst->op[0].u.imm;

				frame->has_calls = 1;
				if ((packed >> 8) > area)
					area = packed >> 8;
			}

			if (inst->opcode == PPC_ALLOCA_ADDR)
				alloca_seen = 1;

			/* The sequences that read the place of the code overwrite the link register as a call does. */
			if (inst->opcode == PPC_GOT_BASE || inst->opcode == PPC_PCREL_ADDR)
				frame->has_calls = 1;

			/* A register an instruction names is in use even when the allocation did not record it. */
			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				if (inst->op[position].kind == CG_OPD_REG) {
					p32_frame_note_register(&named, inst->op[position].u.reg);
				} else if (inst->op[position].kind == CG_OPD_MEM) {
					p32_frame_note_register(&named, inst->op[position].u.mem.base);
					p32_frame_note_register(&named, inst->op[position].u.mem.index);
					if (inst->op[position].u.mem.slot < 0 && inst->op[position].u.mem.base == PPC_R1)
						frame->reads_stack_pointer = 1;
				}
			}
		}
	}

	/* The function's own flag for a call, which the lowering sets. */
	if (func->has_calls)
		frame->has_calls = 1;

	/* Whether there is any slot with a place in the frame. */
	*has_slots = 0;
	mask = func->used_callee_saved | named;
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		slot = cg_slot_at(func, slot_number);
		if (slot->size != 0)
			*has_slots = 1;
	}

	/* r1 moves in a function with a dynamic allocation, so r31 keeps the frame base. */
	if (func->needs_frame_pointer || alloca_seen) {
		frame->uses_frame_pointer = 1;
		mask |= (uint64_t)1 << PPC_R31;
	}

	/* Only the callee-saved registers are saved, floating ones first so that their 8 bytes are aligned. */
	mask &= PPC_GPR_CALLEE_SAVED | PPC_FPR_CALLEE_SAVED;
	frame->saved_count = 0;
	for (reg = PPC_F14;
	     reg <= PPC_F31;
	     reg++) {
		if ((mask & ((uint64_t)1 << reg)) != 0) {
			frame->saved[frame->saved_count] = reg;
			frame->saved_count++;
		}
	}

	for (reg = PPC_R14;
	     reg <= PPC_R31;
	     reg++) {
		if ((mask & ((uint64_t)1 << reg)) != 0) {
			frame->saved[frame->saved_count] = reg;
			frame->saved_count++;
		}
	}

	*area_need = area;
}

/* Marks a register in a mask of the registers 0 to 63, when it is one of them. */
static void
p32_frame_note_register(
	uint64_t *named,
	cg_reg reg)
{
	/* The registers above 63 (r0, the link register, the fields of the condition register) are never saved. */
	if (reg != CG_REG_NONE && reg < 64)
		*named |= (uint64_t)1 << reg;
}

/*
 * Returns the high half of a displacement that does not fit 16 bits: what is
 * added to the base so that the low half, a signed 16-bit value, finishes
 * the address.
 */
static int64_t
p32_displacement_high(
	int64_t displacement)
{
	uint64_t biased;
	int64_t high;

	/* Adds the bias that makes the shift round down, and the 0x8000 that makes the low half signed. */
	biased = (uint64_t)displacement + (uint64_t)0x80000000UL + (uint64_t)0x8000UL;
	high = (int64_t)(biased >> 16) - 0x8000;

	/* Succeeded: the high half. */
	return high;
}

/* Tells whether a displacement fits the signed 16-bit field of a load, a store or an add: 1 or 0. */
static int
p32_displacement_fits(
	int64_t displacement)
{
	/* The field holds -32768 to 32767. */
	if (displacement < P32_DISP_MIN)
		return 0;

	if (displacement > P32_DISP_MAX)
		return 0;

	/* Succeeded: it fits. */
	return 1;
}

/*
 * Inserts one instruction before a position of a block; returns the position
 * after it.
 *
 * Operands that are none are not counted.
 */
static uint32_t
p32_frame_put(
	struct cg_block *block,
	uint32_t position,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;
	unsigned count;

	/* The operands are used from the first up to the last that is given. */
	count = 0;
	if (first.kind != CG_OPD_NONE)
		count = 1;

	if (second.kind != CG_OPD_NONE)
		count = 2;

	if (third.kind != CG_OPD_NONE)
		count = 3;

	/* Inserts the instruction and sets its operands. */
	inst = cg_insert(block, position, opcode, count, NULL);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;

	/* Succeeded: the position after the new instruction. */
	return position + 1;
}

/*
 * Inserts the load or the store of a callee-saved register from or to a
 * place at base plus displacement, before a position of a block; returns the position after it.
 */
static uint32_t
p32_frame_put_save(
	struct cg_block *block,
	uint32_t position,
	cg_reg reg,
	cg_reg base,
	int64_t disp,
	int is_load)
{
	struct cg_operand memory;
	struct cg_operand value;
	uint32_t opcode;
	uint32_t next;

	/* A floating-point register is a doubleword moved with the floating-point instructions; a general one is a word. */
	if (reg >= PPC_F0 && reg <= PPC_F31) {
		memory = cg_opd_mem(base, CG_REG_NONE, 1, disp, 8);
		value = cg_opd_reg(reg, 8);
		if (is_load)
			opcode = PPC_LFD;
		else
			opcode = PPC_STFD;
	} else {
		memory = cg_opd_mem(base, CG_REG_NONE, 1, disp, 4);
		value = cg_opd_reg(reg, 4);
		if (is_load)
			opcode = PPC_LOAD;
		else
			opcode = PPC_STORE;
	}

	/* A load names the register first and a store the place. */
	if (is_load)
		next = p32_frame_put(block, position, opcode, value, memory, cg_opd_none());
	else
		next = p32_frame_put(block, position, opcode, memory, value, cg_opd_none());

	/* Succeeded: the position after the instruction. */
	return next;
}

/*
 * Inserts the prologue at the top of block 0.
 *
 * It saves the link register in the caller's frame (when the function calls), takes the
 * frame from r1 with the back chain written, saves the callee-saved registers and sets
 * r31 to the frame base (when slots are addressed from it).  A frame that one
 * store-with-update cannot reach is taken by subtracting the size, held in r11,
 * from r1 and writing the old r1, kept in r12, as the back chain.
 *
 * Values referenced: [PPCABI] 3 "Function Prologue and Epilogue" (mflr r0, stw r0 4(r1), stwu r1 -N(r1)).
 */
static void
p32_frame_insert_prologue(
	struct cg_func *func,
	const struct p32_frame *frame)
{
	struct cg_block *block;
	struct cg_operand r0;
	struct cg_operand r1;
	struct cg_operand r11;
	struct cg_operand r12;
	uint32_t position;
	unsigned number;

	block = cg_block_at(func, 0);
	r0 = cg_opd_reg(PPC_R0, 4);
	r1 = cg_opd_reg(PPC_R1, 4);
	r11 = cg_opd_reg(PPC_R11, 4);
	r12 = cg_opd_reg(PPC_R12, 4);
	position = 0;

	/* Saves the return address where the function's caller keeps room for it. */
	if (frame->has_calls) {
		position = p32_frame_put(block, position, PPC_MFLR, r0, cg_opd_none(), cg_opd_none());
		position = p32_frame_put(block, position, PPC_STORE, cg_opd_mem(PPC_R1, CG_REG_NONE, 1, P32_LR_SAVE_OFFSET, 4), r0, cg_opd_none());
	}

	/* Takes the frame, with the old r1 written at the new one as the back chain. */
	if (frame->size != 0 && frame->size <= P32_FRAME_SMALL) {
		position = p32_frame_put(block, position, PPC_STU, cg_opd_mem(PPC_R1, CG_REG_NONE, 1, -(int64_t)frame->size, 4), r1, cg_opd_none());
	} else if (frame->size != 0) {
		/* The size is built in r11 from its two halves and subtracted from r1. */
		position = p32_frame_put(block, position, PPC_MR, r12, r1, cg_opd_none());
		position = p32_frame_put(block, position, PPC_LIS, r11, cg_opd_imm((int64_t)(frame->size >> 16), 8), cg_opd_none());
		position = p32_frame_put(block, position, PPC_ORI, r11, r11, cg_opd_imm((int64_t)(frame->size & 0xFFFFU), 8));
		position = p32_frame_put(block, position, PPC_SUBF, r1, r11, r1);
		position = p32_frame_put(block, position, PPC_STORE, cg_opd_mem(PPC_R1, CG_REG_NONE, 1, 0, 4), r12, cg_opd_none());
	}

	/* Saves the callee-saved registers the function uses, above the outgoing area. */
	for (number = 0;
	     number < frame->saved_count;
	     number++)
		position = p32_frame_put_save(block, position, frame->saved[number], PPC_R1, (int64_t)frame->save_offset[number], 0);

	/* The frame base register takes r1 once r1 has its final value. */
	if (frame->uses_frame_pointer)
		position = p32_frame_put(block, position, PPC_MR, cg_opd_reg(PPC_R31, 4), r1, cg_opd_none());
}

/*
 * Inserts the epilogue before the return at a position of a block; returns
 * the position of the return after the insertion.
 *
 * It restores the callee-saved registers, gives the frame back (from the frame
 * base by adding the size, which also lets r31 be restored last since the slots
 * are addressed from it), and restores the link register from the caller's
 * frame.
 */
static uint32_t
p32_frame_insert_epilogue(
	struct cg_block *block,
	uint32_t position,
	const struct p32_frame *frame)
{
	struct cg_operand r0;
	struct cg_operand r1;
	cg_reg base;
	unsigned number;
	unsigned frame_register_number;
	int has_frame_register;

	r0 = cg_opd_reg(PPC_R0, 4);
	r1 = cg_opd_reg(PPC_R1, 4);
	base = PPC_R1;
	if (frame->uses_frame_pointer)
		base = PPC_R31;

	/* Restores the saved registers from where they were saved, r31 last because it is the base. */
	has_frame_register = 0;
	frame_register_number = 0;
	for (number = 0;
	     number < frame->saved_count;
	     number++) {
		if (frame->uses_frame_pointer && frame->saved[number] == PPC_R31) {
			has_frame_register = 1;
			frame_register_number = number;
			continue;
		}

		position = p32_frame_put_save(block, position, frame->saved[number], base, (int64_t)frame->save_offset[number], 1);
	}

	/*
	 * Gives the frame back: r1 is the frame base plus the size, from r31 when r1 moved.  The back chain
	 * is not read, since a dynamic allocation may have left it overwritten (the block can reach into the
	 * header of the frame it was taken from).
	 */
	if (frame->size != 0)
		position = p32_frame_put(block, position, PPC_ADDI, r1, cg_opd_mem(base, CG_REG_NONE, 1, (int64_t)frame->size, 4), cg_opd_none());

	/* r31 comes back last: it is the base of the load, which has gone with r1. */
	if (has_frame_register)
		position = p32_frame_put_save(block, position, PPC_R31, PPC_R31, (int64_t)frame->save_offset[frame_register_number], 1);

	/* The return address is in the caller's frame, which r1 now points at. */
	if (frame->has_calls) {
		position = p32_frame_put(block, position, PPC_LOAD, r0, cg_opd_mem(PPC_R1, CG_REG_NONE, 1, P32_LR_SAVE_OFFSET, 4), cg_opd_none());
		position = p32_frame_put(block, position, PPC_MTLR, r0, cg_opd_none(), cg_opd_none());
	}

	/* Succeeded: where the return is now. */
	return position;
}

/*
 * Rewrites the memory operands whose displacement does not fit 16 bits, and
 * the addresses of memory, into forms that do.
 *
 * An address of memory (ADDI with a memory operand) becomes an add of the
 * displacement to the base, in two when the displacement needs 32 bits.
 * Any other access gets the high half of the displacement added to the base
 * in a register first: the destination of a load of a general register, and
 * r11 (or r12 when r11 is the value being stored) otherwise, which are the
 * scratch registers nothing else holds across a memory access.
 */
static void
p32_frame_fix_displacements(
	struct cg_func *func)
{
	struct cg_block *block;
	struct cg_inst *inst;
	struct cg_inst *added;
	struct cg_mem *mem;
	int64_t displacement;
	int64_t high;
	int64_t low;
	uint32_t block_number;
	uint32_t inst_number;
	cg_reg base;
	cg_reg temporary;
	unsigned position;
	int is_store;

	/* Looks at every instruction that has a memory operand. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		inst_number = 0;
		while (inst_number < cg_inst_count(block)) {
			inst = cg_inst_at(block, inst_number);

			/* Finds the memory operand: the second of a load and an address, the first of a store. */
			position = CG_MAX_OPERANDS;
			is_store = 0;
			if (inst->opcode == PPC_LOAD || inst->opcode == PPC_LFS || inst->opcode == PPC_LFD)
				position = 1;

			if (inst->opcode == PPC_ADDI && inst->operand_count == 2)
				position = 1;

			if (inst->opcode == PPC_STORE || inst->opcode == PPC_STU || inst->opcode == PPC_STFS || inst->opcode == PPC_STFD) {
				position = 0;
				is_store = 1;
			}

			if (position == CG_MAX_OPERANDS) {
				inst_number++;
				continue;
			}

			/* A slot of the global offset table (or a thread-local one) is named by its symbol and r30, which the assembler turns into the offset. */
			mem = &inst->op[position].u.mem;
			if (inst->op[position].kind == CG_OPD_MEM && mem->symbol != 0 && (mem->ref == CG_REF_GOT || mem->ref == CG_REF_TLS_IE) && mem->base == PPC_R30) {
				inst_number++;
				continue;
			}

			/* Every slot has been named by a register by now. */
			if (inst->op[position].kind != CG_OPD_MEM || mem->slot >= 0 || mem->symbol != 0)
				zc_internal_error(__FILE__, __LINE__, "memory operand that is not resolved");

			displacement = mem->disp;

			/* A displacement that fits needs no change, except that an address of memory becomes a plain add. */
			if (p32_displacement_fits(displacement)) {
				if (inst->opcode == PPC_ADDI) {
					base = mem->base;
					inst->operand_count = 3;
					inst->op[1] = cg_opd_reg(base, 4);
					inst->op[2] = cg_opd_imm(displacement, 8);
				}

				inst_number++;
				continue;
			}

			/* A displacement of more than 32 bits is a frame too large. */
			high = p32_displacement_high(displacement);
			low = displacement - high * 65536;
			if (high < -32768 || high > 32767)
				zc_internal_error(__FILE__, __LINE__, "displacement too large");

			base = mem->base;

			/* An address of memory is the base plus the high half, plus the low half. */
			if (inst->opcode == PPC_ADDI) {
				temporary = inst->op[0].u.reg;
				inst->opcode = PPC_ADDIS;
				inst->operand_count = 3;
				inst->op[1] = cg_opd_reg(base, 4);
				inst->op[2] = cg_opd_imm(high, 8);
				added = cg_insert(block, inst_number + 1, PPC_ADDI, 3, NULL);
				added->op[0] = cg_opd_reg(temporary, 4);
				added->op[1] = cg_opd_reg(temporary, 4);
				added->op[2] = cg_opd_imm(low, 8);
				inst_number += 2;
				continue;
			}

			/* The register that holds base plus the high half: a loaded register itself, else a scratch register that is not the stored one. */
			temporary = PPC_R11;
			if (inst->opcode == PPC_LOAD)
				temporary = inst->op[0].u.reg;

			if (is_store && inst->op[1].kind == CG_OPD_REG && inst->op[1].u.reg == PPC_R11)
				temporary = PPC_R12;

			mem->base = temporary;
			mem->disp = low;
			added = cg_insert(block, inst_number, PPC_ADDIS, 3, NULL);
			added->op[0] = cg_opd_reg(temporary, 4);
			added->op[1] = cg_opd_reg(base, 4);
			added->op[2] = cg_opd_imm(high, 8);
			inst_number += 2;
		}
	}
}

/* Tells whether a type lives in a register pair: only a 64-bit integer does. */
static int
p32_is_pair(
	enum ir_type type)
{
	/* A 64-bit integer is split in two registers. */
	if (type == IR_I64)
		return 1;

	return 0;
}

/*
 * Puts the address of a symbol plus an offset in a register.
 *
 * Code that is not position independent names the symbol's address: the high half made by lis and the low half added
 * by addi, both named by the symbol.  In position-independent code a symbol with internal linkage is at a distance
 * from the place that the link knows, so the address is made from the place (the assembler makes a section's symbol
 * and an offset of it, which the table's slots cannot name); any other symbol's address is read from its slot of the
 * global offset table, whose start r30 holds, and the offset is added to it.
 *
 * The shared core calls this for every operand that is a symbol.
 */
static void
p32_symbol_address(
	struct ppc_isel *isel,
	cg_reg dest,
	uint32_t symbol,
	int64_t offset)
{
	const struct ir_symbol *definition;
	struct cg_operand slot;
	cg_reg high;
	cg_reg amount;

	/* A thread-local symbol is reached through the thread pointer. */
	definition = ir_symbol_at(isel->module, symbol);
	if (definition->thread_local) {
		p32_lower_tls_address(isel, dest, symbol, offset);
		return;
	}

	/* In position-independent code a symbol with internal linkage is the distance from the place that made its address. */
	if (isel->pic && definition->linkage == IR_LINK_INTERNAL) {
		p32_emit2(isel, PPC_PCREL_ADDR, p32_reg(dest), cg_opd_sym(symbol + 1, offset, CG_REF_PCREL));
		return;
	}

	/* Any other symbol's address is read from its slot of the table, and the offset is added. */
	if (isel->pic) {
		slot = cg_opd_symmem(symbol + 1, 0, CG_REF_GOT, 4);
		slot.u.mem.base = PPC_R30;
		p32_emit2(isel, PPC_LOAD, p32_reg(dest), slot);
		if (offset == 0)
			return;

		/* An offset that fits the 16-bit field is added directly, any other is made in a register first. */
		if (offset >= -32768 && offset <= 32767) {
			p32_emit3(isel, PPC_ADDI, p32_reg(dest), p32_reg(dest), p32_imm(offset));
			return;
		}

		amount = ppc_isel_constant(isel, offset, 4);
		p32_emit3(isel, PPC_ADD, p32_reg(dest), p32_reg(dest), p32_reg(amount));
		return;
	}

	/* The high half, then the low half added to it; the assembler text names which half each one is. */
	high = p32_new_gpr(isel);
	p32_emit2(isel, PPC_LIS, p32_reg(high), cg_opd_sym(symbol + 1, offset, CG_REF_PCREL));
	p32_emit3(isel, PPC_ADDI, p32_reg(dest), p32_reg(high), cg_opd_sym(symbol + 1, offset, CG_REF_PCREL));
}

/*
 * Puts the address of a thread-local symbol plus an offset in a register.
 *
 * The thread pointer is r2, and the thread-local blocks are above it (variant I).  Which sequence is written depends on
 * where the code may run:
 *
 * - Code that may go into a shared object (general-dynamic) asks __tls_get_addr, through the procedure linkage table,
 *   for the address: r3 is made from the pair of words the link keeps for the symbol in the global offset table (r30
 *   holds the table's start), and the call returns the address in r3.
 * - A symbol this module does not define, in position-independent code (initial-exec): the offset from the thread
 *   pointer is read from the symbol's word of the table and added to r2.  The table, and so r30, is only there in
 *   position-independent code.
 * - Any other symbol has a constant offset from the thread pointer once the link is made, so its address is the high
 *   half of the offset added to r2 and then the low half (local-exec).  A static link, which knows the offset of every
 *   thread-local symbol of the output, takes this for the symbol of another module too.
 *
 * Values referenced: [PPC32ABI] thread-local storage (local-exec: the @tprel@ha and @tprel@l halves added to r2;
 * initial-exec: lwz of x@got@tprel(r30) and an add whose operand is x@tls; general-dynamic: addi r3, r30, x@got@tlsgd
 * and bl __tls_get_addr(x@tlsgd)@plt).
 */
static void
p32_lower_tls_address(
	struct ppc_isel *isel,
	cg_reg dest,
	uint32_t symbol,
	int64_t offset)
{
	const struct ir_symbol *definition;
	struct cg_operand slot;
	struct cg_inst *call;
	cg_reg word;

	definition = ir_symbol_at(isel->module, symbol);

	/* General-dynamic: the call finds the address in r3, and the offset is added after it. */
	if (isel->module->may_be_shared) {
		/* The pair of words is named from the table's pointer, which only position-independent code keeps. */
		if (!isel->pic) {
			zc_error(isel->diag, NULL, "%s: ppc32 general-dynamic thread-local access needs position-independent code", isel->out->name);
			return;
		}

		p32_emit3(isel, PPC_ADDI, p32_reg(PPC_R3), p32_reg(PPC_R30), cg_opd_sym(symbol + 1, 0, CG_REF_TLS_GD));

		/* The call's first operand names the thread-local symbol; the text of the call names the function. */
		call = p32_append(isel, PPC_BL, 2);
		call->op[0] = cg_opd_sym(symbol + 1, 0, CG_REF_TLS_GD);
		call->op[1] = p32_imm(1);
		isel->out->has_calls = 1;

		p32_move(isel, dest, PPC_R3);
		if (offset != 0)
			p32_add_constant(isel, dest, dest, offset);

		return;
	}

	/* Initial-exec: the offset is read from the symbol's word of the table, and added to the thread pointer by an add that names the symbol. */
	if (isel->pic && !definition->defined) {
		word = p32_new_gpr(isel);
		slot = cg_opd_symmem(symbol + 1, 0, CG_REF_TLS_IE, 4);
		slot.u.mem.base = PPC_R30;
		p32_emit2(isel, PPC_LOAD, p32_reg(word), slot);
		p32_emit3(isel, PPC_ADD, p32_reg(dest), p32_reg(word), cg_opd_sym(symbol + 1, 0, CG_REF_TLS_IE));
		if (offset != 0)
			p32_add_constant(isel, dest, dest, offset);

		return;
	}

	/* Local-exec: the high half of the offset from the thread pointer, then the low half added to it. */
	p32_emit3(isel, PPC_ADDIS, p32_reg(dest), p32_reg(PPC_R2), cg_opd_sym(symbol + 1, offset, CG_REF_TLS_LE));
	p32_emit3(isel, PPC_ADDI, p32_reg(dest), p32_reg(dest), cg_opd_sym(symbol + 1, offset, CG_REF_TLS_LE));
}

/*
 * Tells whether a symbol is defined in this module with internal linkage.
 *
 * No other module can replace such a symbol, and the assembler does not export it, so a call to it needs no procedure
 * linkage table entry in position-independent code.
 */
static int
p32_symbol_is_bound_here(
	const struct ir_module *module,
	uint32_t symbol)
{
	const struct ir_symbol *definition;

	/* An undefined symbol is bound here only when it is non-weak and hidden or internal. */
	definition = ir_symbol_at(module, symbol);
	if (!definition->defined) {
		if (definition->weak)
			return 0;
		if (definition->visibility == ZC_STV_HIDDEN || definition->visibility == ZC_STV_INTERNAL)
			return 1;
		return 0;
	}

	/* A static definition cannot be interposed. */
	if (definition->linkage == IR_LINK_INTERNAL)
		return 1;

	/* A definition that is not exported cannot be replaced at run time either. */
	if (definition->visibility == ZC_STV_HIDDEN || definition->visibility == ZC_STV_PROTECTED || definition->visibility == ZC_STV_INTERNAL)
		return 1;

	/* Succeeded: an exported definition may be replaced. */
	return 0;
}

/*
 * Tells whether an operand needs the table's pointer in r30: a slot of the table (a memory operand based on r30) or a
 * call that may go through the procedure linkage table, whose stub reads the table through r30.
 */
static int
p32_operand_needs_got(
	const struct cg_operand *operand)
{
	/* A slot of the table. */
	if (operand->kind == CG_OPD_MEM && operand->u.mem.base == PPC_R30)
		return 1;

	/* A call through the procedure linkage table, and the general-dynamic call, which names the table's pair of words. */
	if (operand->kind == CG_OPD_SYM && (operand->u.sym.ref == CG_REF_CALL || operand->u.sym.ref == CG_REF_TLS_GD))
		return 1;

	/* Nothing else does. */
	return 0;
}

/*
 * Puts the instruction that makes the table's pointer at the start of a function that uses it.
 *
 * It overwrites the link register, so the frame saves the return address first (the frame layout counts the
 * instruction as a call).  A function that never touches the table does not set it up.
 */
static void
p32_insert_got_base(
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
				if (p32_operand_needs_got(&inst->op[position]))
					needed = 1;
			}
		}
	}

	/* The first instruction of the entry block puts the table's start in r30. */
	if (!needed)
		return;

	got = cg_insert(cg_block_at(func, 0), 0, PPC_GOT_BASE, 1, NULL);
	got->op[0] = cg_opd_reg(PPC_R30, 4);
}

/* Returns the state of this CPU's lowering that the shared state is the first member of. */
static struct p32_isel *
p32_state(
	struct ppc_isel *isel)
{
	/* The shared state is the first member, so the pointers are the same address. */
	return (struct p32_isel *)(void *)isel;
}

/* Appends an empty instruction to the block being lowered. */
static struct cg_inst *
p32_append(
	struct ppc_isel *isel,
	uint32_t opcode,
	unsigned operand_count)
{
	struct cg_block *block;
	struct cg_inst *inst;

	/* Finds the machine block and adds the instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	inst = cg_append(block, opcode, operand_count, NULL);

	/* Succeeded: the instruction, whose operands the caller fills. */
	return inst;
}

/* Appends an instruction of no operand. */
static void
p32_emit0(
	struct ppc_isel *isel,
	uint32_t opcode)
{
	p32_append(isel, opcode, 0);
}

/* Appends an instruction of one operand. */
static void
p32_emit1(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operand. */
	inst = p32_append(isel, opcode, 1);
	inst->op[0] = first;
}

/* Appends an instruction of two operands. */
static void
p32_emit2(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = p32_append(isel, opcode, 2);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Appends an instruction of three operands. */
static void
p32_emit3(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = p32_append(isel, opcode, 3);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Appends an instruction of four operands. */
static void
p32_emit4(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third,
	struct cg_operand fourth)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = p32_append(isel, opcode, 4);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
	inst->op[3] = fourth;
}

/* Returns a register operand of a word. */
static struct cg_operand
p32_reg(
	cg_reg reg)
{
	return cg_opd_reg(reg, 4);
}

/* Returns an immediate operand. */
static struct cg_operand
p32_imm(
	int64_t value)
{
	return cg_opd_imm(value, 8);
}

/* Returns a new virtual register of the general class. */
static cg_reg
p32_new_gpr(
	struct ppc_isel *isel)
{
	return cg_vreg_new(isel->out, PPC_CLASS_GPR);
}

/* Adds a machine block that no IR block names and returns its number. */
static uint32_t
p32_new_block(
	struct ppc_isel *isel)
{
	struct cg_block *block;

	block = cg_block_new(isel->out);

	/* Succeeded: the number of the new block. */
	return block->index;
}

/* Returns the machine block of an IR block. */
static uint32_t
p32_ir_block(
	const struct ppc_isel *isel,
	uint32_t block)
{
	/* The entry block comes first, so every IR block moves up by the base. */
	return block + isel->block_base;
}

/* Returns the value of 32 bits as a signed number. */
static int64_t
p32_sext32(
	uint32_t value)
{
	if ((value & 0x80000000U) != 0)
		return (int64_t)value - ((int64_t)1 << 32);

	/* Succeeded: a non-negative value. */
	return (int64_t)value;
}

/* Copies one register to another. */
static void
p32_move(
	struct ppc_isel *isel,
	cg_reg dest,
	cg_reg source)
{
	p32_emit2(isel, PPC_MR, p32_reg(dest), p32_reg(source));
}

/*
 * Returns the memory operand of size bytes at base plus offset.
 *
 * The displacement of a load or a store is 16 signed bits, so a place that is
 * farther (a parameter far into a very long argument list) is reached through
 * a register that holds the sum.
 */
static struct cg_operand
p32_stack_memory(
	struct ppc_isel *isel,
	cg_reg base,
	int64_t offset,
	unsigned size)
{
	cg_reg sum;

	/* A place the displacement reaches. */
	if (offset >= -32768 && offset + (int64_t)size - 1 <= 32767)
		return cg_opd_mem(base, CG_REG_NONE, 1, offset, size);

	/* Any other is the sum in a register. */
	sum = p32_new_gpr(isel);
	p32_add_constant(isel, sum, base, offset);

	/* Succeeded: the memory operand on the sum. */
	return cg_opd_mem(sum, CG_REG_NONE, 1, 0, size);
}

/* Loads a value of 16 signed bits. */
static void
p32_load_small(
	struct ppc_isel *isel,
	cg_reg dest,
	int64_t value)
{
	p32_emit2(isel, PPC_LI, p32_reg(dest), p32_imm(value));
}

/* Adds a constant to a register: one addi when it fits 16 signed bits, else the constant in a register. */
static void
p32_add_constant(
	struct ppc_isel *isel,
	cg_reg dest,
	cg_reg source,
	int64_t value)
{
	cg_reg constant;

	if (value >= -32768 && value <= 32767) {
		p32_emit3(isel, PPC_ADDI, p32_reg(dest), p32_reg(source), p32_imm(value));
		return;
	}

	/* Any other constant is made in a register first. */
	constant = ppc_isel_constant(isel, (uint64_t)value, 4);
	p32_emit3(isel, PPC_ADD, p32_reg(dest), p32_reg(source), p32_reg(constant));
}

/* Appends a branch on cr0 to a block. */
static void
p32_branch(
	struct ppc_isel *isel,
	enum ppc_cond condition,
	uint32_t block)
{
	p32_emit3(isel, PPC_BC, p32_imm(0), p32_imm((int64_t)condition), cg_opd_block(block));
}

/* Appends a jump to a block. */
static void
p32_jump(
	struct ppc_isel *isel,
	uint32_t block)
{
	p32_emit1(isel, PPC_B, cg_opd_block(block));
}

/*
 * Returns a register that holds the value of an operand of at most a word: the
 * register of an IR register, a new register with a constant or one with the
 * address of a symbol.
 */
static cg_reg
p32_value(
	struct ppc_isel *isel,
	const struct ir_operand *operand)
{
	cg_reg reg;

	/* Takes the value by what the operand is. */
	switch (operand->kind) {
	case IR_OPD_VREG:
		reg = isel->vreg_map[operand->u.vreg];
		if (reg == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "value that has no register");
		break;

	case IR_OPD_IMM:
		reg = ppc_isel_constant(isel, operand->u.imm, 4);
		break;

	case IR_OPD_GLOBAL:
		reg = p32_new_gpr(isel);
		p32_symbol_address(isel, reg, operand->u.global.symbol, operand->u.global.offset);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that is no value");
		reg = CG_REG_NONE;
		break;
	}

	/* Succeeded: the register. */
	return reg;
}

/* Returns the two registers of a 64-bit operand: the pair of a register, or two registers that hold a constant. */
static struct cg_pair
p32_pair_source(
	struct ppc_isel *isel,
	const struct ir_operand *operand)
{
	struct cg_pair pair;

	if (operand->kind == IR_OPD_VREG)
		return cg_pair_of(&isel->pairs, operand->u.vreg);

	if (operand->kind != IR_OPD_IMM)
		zc_internal_error(__FILE__, __LINE__, "64-bit operand that is no value");

	/* A constant is two words made one after the other. */
	pair.low = ppc_isel_constant(isel, operand->u.imm & 0xffffffffU, 4);
	pair.high = ppc_isel_constant(isel, operand->u.imm >> 32, 4);

	/* Succeeded: the two registers. */
	return pair;
}

/* Binds a stand-in IR register to a machine register and returns it as an operand. */
static struct ir_operand
p32_bind(
	struct p32_isel *state,
	unsigned which,
	cg_reg reg)
{
	ir_vreg stand_in;

	stand_in = state->spare_base + which;
	state->base.vreg_map[stand_in] = reg;
	state->base.folded_address[stand_in] = NULL;

	/* Succeeded: the register as an operand. */
	return ir_opd_vreg(stand_in);
}

/* Binds the destination stand-in to the address of a frame slot, which the core folds into the access. */
static struct ir_operand
p32_bind_slot(
	struct p32_isel *state,
	uint32_t slot)
{
	ir_vreg stand_in;

	stand_in = state->spare_base + P32_SPARE_DEST_ADDRESS;
	memset(&state->folded_slot, 0, sizeof(state->folded_slot));
	state->folded_slot.op = IR_SLOTADDR;
	state->folded_slot.slot = slot;
	state->base.vreg_map[stand_in] = CG_REG_NONE;
	state->base.folded_address[stand_in] = &state->folded_slot;

	/* Succeeded: the stand-in as an operand. */
	return ir_opd_vreg(stand_in);
}

/* Returns one half of a 64-bit operand as an operand of 32 bits: a stand-in bound to the half of a register, or the half of a constant. */
static struct ir_operand
p32_half(
	struct p32_isel *state,
	unsigned which,
	const struct ir_operand *source,
	int high)
{
	struct cg_pair pair;
	struct ir_operand half;
	uint64_t bits;

	/* The half of a register is a machine register of the pair. */
	if (source->kind == IR_OPD_VREG) {
		pair = cg_pair_of(&state->base.pairs, source->u.vreg);
		if (high)
			half = p32_bind(state, which, pair.high);
		else
			half = p32_bind(state, which, pair.low);

		return half;
	}

	if (source->kind != IR_OPD_IMM)
		zc_internal_error(__FILE__, __LINE__, "64-bit operand that is no value");

	/* The half of a constant is a constant. */
	bits = source->u.imm;
	if (high)
		bits = bits >> 32;

	/* Succeeded: the half as an immediate. */
	return ir_opd_imm(bits & 0xffffffffU);
}

/* Returns an operand a core call may use as an address: a register is itself, a symbol or a constant is made in a register first. */
static struct ir_operand
p32_address_operand(
	struct p32_isel *state,
	const struct ir_operand *address)
{
	cg_reg reg;

	if (address->kind == IR_OPD_VREG)
		return *address;

	/* A constant address and a symbol are made once, not once for each access. */
	if (address->kind == IR_OPD_IMM) {
		reg = ppc_isel_constant(&state->base, address->u.imm, 4);
	} else {
		reg = p32_new_gpr(&state->base);
		p32_symbol_address(&state->base, reg, address->u.global.symbol, address->u.global.offset);
	}

	/* Succeeded: the register as an operand. */
	return p32_bind(state, P32_SPARE_SOURCE_ADDRESS, reg);
}

/* Calls the core for a word instruction of two operands whose result goes to a given register. */
static void
p32_run_word(
	struct p32_isel *state,
	enum ir_op op,
	enum ir_type type,
	cg_reg result,
	const struct ir_operand *first,
	const struct ir_operand *second)
{
	struct ir_inst inst;

	/* The stand-in instruction has the operation, the type, the result and the operands the core reads. */
	memset(&inst, 0, sizeof(inst));
	inst.op = op;
	inst.type = type;
	inst.from_type = type;
	inst.result = state->spare_base + P32_SPARE_RESULT;
	inst.a[0] = *first;
	if (second != NULL)
		inst.a[1] = *second;

	p32_bind(state, P32_SPARE_RESULT, result);
	ppc_isel_word_op(&state->base, &inst);
}

/* Calls the core for an extension of a byte or a half to 32 bits whose result goes to a given register. */
static void
p32_run_convert(
	struct p32_isel *state,
	enum ir_op op,
	enum ir_type from_type,
	cg_reg result,
	const struct ir_operand *source)
{
	struct ir_inst inst;

	memset(&inst, 0, sizeof(inst));
	inst.op = op;
	inst.type = IR_I32;
	inst.from_type = from_type;
	inst.result = state->spare_base + P32_SPARE_RESULT;
	inst.a[0] = *source;

	p32_bind(state, P32_SPARE_RESULT, result);
	ppc_isel_word_op(&state->base, &inst);
}

/* Calls the core for the constant of 32 bits that goes to a register. */
static void
p32_run_constant(
	struct p32_isel *state,
	cg_reg result,
	uint32_t value)
{
	struct ir_inst inst;

	memset(&inst, 0, sizeof(inst));
	inst.op = IR_CONST;
	inst.type = IR_I32;
	inst.result = state->spare_base + P32_SPARE_RESULT;
	inst.imm_low = value;

	p32_bind(state, P32_SPARE_RESULT, result);
	ppc_isel_word_op(&state->base, &inst);
}

/*
 * Calls the core for a load or a store of 32 bits or less at an address
 * plus an offset: the loaded value goes to the register, or the stored value
 * is the operand.
 */
static void
p32_run_memory(
	struct p32_isel *state,
	enum ir_op op,
	enum ir_type type,
	cg_reg value,
	const struct ir_operand *address,
	int64_t offset,
	const struct ir_operand *stored)
{
	struct ir_inst inst;

	memset(&inst, 0, sizeof(inst));
	inst.op = op;
	inst.type = type;
	inst.a[0] = *address;
	inst.offset = offset;
	inst.align = 1;
	if (op == IR_LOAD) {
		inst.result = state->spare_base + P32_SPARE_RESULT;
		p32_bind(state, P32_SPARE_RESULT, value);
	} else {
		inst.a[1] = *stored;
	}

	ppc_isel_load_store(&state->base, &inst);
}

/* Calls the core for a copy of a block of memory. */
static void
p32_run_block_copy(
	struct p32_isel *state,
	const struct ir_operand *destination,
	const struct ir_operand *source,
	uint64_t size,
	unsigned align)
{
	struct ir_inst inst;

	memset(&inst, 0, sizeof(inst));
	inst.op = IR_MEMCPY;
	inst.a[0] = *destination;
	inst.a[1] = *source;
	inst.size = size;
	inst.align = align;
	if (inst.align == 0)
		inst.align = 1;

	ppc_isel_load_store(&state->base, &inst);
}

/* Adds one operand's register to the use counts. */
static void
p32_note_use(
	unsigned *use_count,
	const struct ir_operand *operand)
{
	/* Only a register operand is a use of a register. */
	if (operand->kind == IR_OPD_VREG)
		use_count[operand->u.vreg]++;
}

/*
 * Counts the uses of every IR register of the function and finds the slot
 * addresses that fold into the one load, store, copy or fill that uses them.
 */
static void
p32_count_uses(
	struct p32_isel *state)
{
	struct ppc_isel *isel;
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_inst **definition;
	unsigned *definition_count;
	unsigned *bad_use;
	size_t register_total;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned operand_number;
	unsigned number;
	ir_vreg address;
	int memory_access;

	isel = &state->base;
	func = isel->func;
	state->spare_base = func->vreg_count + 1;
	register_total = (size_t)func->vreg_count + 1 + P32_SPARE_COUNT;

	/* Makes the tables indexed by IR register; the stand-ins have an entry each. */
	isel->use_count = zc_arena_alloc(isel->arena, register_total * sizeof(unsigned), sizeof(unsigned));
	isel->folded_address = zc_arena_alloc(isel->arena, register_total * sizeof(const struct ir_inst *), sizeof(const struct ir_inst *));
	definition = zc_arena_alloc(isel->arena, register_total * sizeof(const struct ir_inst *), sizeof(const struct ir_inst *));
	definition_count = zc_arena_alloc(isel->arena, register_total * sizeof(unsigned), sizeof(unsigned));
	bad_use = zc_arena_alloc(isel->arena, register_total * sizeof(unsigned), sizeof(unsigned));

	/* Counts every use and notes where each register is defined; a use of an address other than as the first operand of an access spoils the folding. */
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
			memory_access = (inst->op == IR_LOAD || inst->op == IR_STORE || inst->op == IR_MEMCPY || inst->op == IR_MEMSET);

			for (operand_number = 0;
			     operand_number < 3;
			     operand_number++) {
				p32_note_use(isel->use_count, &inst->a[operand_number]);
				if (inst->a[operand_number].kind == IR_OPD_VREG && !(memory_access && operand_number == 0))
					bad_use[inst->a[operand_number].u.vreg]++;
			}

			/* A call also reads its callee, its arguments and the address its result goes to; none of them is a folded access. */
			if (inst->op == IR_CALL) {
				p32_note_use(isel->use_count, &inst->call->callee);
				p32_note_use(isel->use_count, &inst->call->ret_address);
				if (inst->call->callee.kind == IR_OPD_VREG)
					bad_use[inst->call->callee.u.vreg]++;

				if (inst->call->ret_address.kind == IR_OPD_VREG)
					bad_use[inst->call->ret_address.u.vreg]++;

				for (number = 0;
				     number < inst->call->arg_count;
				     number++) {
					p32_note_use(isel->use_count, &inst->call->args[number].value);
					if (inst->call->args[number].value.kind == IR_OPD_VREG)
						bad_use[inst->call->args[number].value.u.vreg]++;
				}
			}

			if (inst->result != 0) {
				definition_count[inst->result]++;
				definition[inst->result] = inst;
			}
		}
	}

	/* A slot address that is defined once and used once, as the address of an access, needs no register of its own. */
	for (number = 1;
	     number <= func->vreg_count;
	     number++) {
		address = number;
		if (definition[address] == NULL || definition[address]->op != IR_SLOTADDR)
			continue;

		if (definition_count[address] != 1 || isel->use_count[address] != 1 || bad_use[address] != 0)
			continue;

		isel->folded_address[address] = definition[address];
	}
}

/* Gives every IR register its machine form (a register or a pair) and every IR slot a machine slot. */
static void
p32_map_registers(
	struct p32_isel *state)
{
	struct ppc_isel *isel;
	const struct ir_func *func;
	const struct ir_slot *ir_slot;
	enum ir_type type;
	uint32_t slot_number;
	uint32_t register_number;

	isel = &state->base;
	func = isel->func;
	state->ir_slot_count = (uint32_t)func->slots.count;

	/* Makes the maps; a register that lives in a pair has no entry in the register map. */
	isel->vreg_map = zc_arena_alloc(isel->arena, ((size_t)func->vreg_count + 1 + P32_SPARE_COUNT) * sizeof(cg_reg), sizeof(cg_reg));
	isel->slot_map = zc_arena_alloc(isel->arena, ((size_t)state->ir_slot_count + 1) * sizeof(int32_t), sizeof(int32_t));

	/* Gives the 64-bit values their two halves. */
	cg_pair_map_init(&isel->pairs, isel->out, func, PPC_CLASS_GPR, p32_is_pair);

	/* Creates the frame slots first and in order, so that IR slot n is machine slot n. */
	for (slot_number = 0;
	     slot_number < state->ir_slot_count;
	     slot_number++) {
		ir_slot = ir_slot_at(func, slot_number);
		isel->slot_map[slot_number] = (int32_t)cg_slot_new(isel->out, ir_slot->size, ir_slot->align);

		/* The object's scope decides which other slots may share its bytes. */
		cg_slot_at(isel->out, (uint32_t)isel->slot_map[slot_number])->scope = ir_slot->scope;
	}

	/* Gives each register of the function its form. */
	for (register_number = 1;
	     register_number <= func->vreg_count;
	     register_number++) {
		type = ir_vreg_type(func, register_number);
		if (cg_pair_is(&isel->pairs, register_number))
			continue;

		switch (type) {
		case IR_I8:
		case IR_I16:
		case IR_I32:
			isel->vreg_map[register_number] = cg_vreg_new(isel->out, PPC_CLASS_GPR);
			break;

		case IR_F32:
		case IR_F64:
			isel->vreg_map[register_number] = cg_vreg_new(isel->out, PPC_CLASS_FPR);
			break;

		default:
			zc_internal_error(__FILE__, __LINE__, "register of a type ppc32 has no register for");
			break;
		}
	}
}

/*
 * Lowers the entry: saves the argument registers of a variable argument
 * function, then copies the parameters out of the places the calling
 * convention put them.
 *
 * A parameter on the stack is read through the back chain (the word at 0(r1)
 * is the caller's r1, and the caller's parameter area starts 8 bytes above
 * it), so the frame size does not matter here.  Every register is read before
 * an aggregate is copied, because copying a large one calls the library.
 */
static void
p32_lower_entry(
	struct p32_isel *state)
{
	struct ppc_isel *isel;
	const struct ir_func *func;
	const struct ir_param *param;
	const struct p32_arg_loc *loc;
	struct p32_call_layout *layout;
	enum ir_type *types;
	const struct ir_agg **aggs;
	cg_reg *pointers;
	cg_reg base;
	cg_reg first;
	struct cg_pair pair;
	struct cg_operand memory;
	struct ir_operand destination;
	struct ir_operand source;
	unsigned count;
	unsigned number;
	unsigned size;
	int64_t offset;
	int needs_base;

	isel = &state->base;
	func = isel->func;
	count = (unsigned)func->params.count;
	layout = &isel->params.p32;

	/* Lays out the parameters as a caller would have placed them. */
	types = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(enum ir_type), sizeof(enum ir_type));
	aggs = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(const struct ir_agg *), sizeof(const struct ir_agg *));
	pointers = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(cg_reg), sizeof(cg_reg));
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		types[number] = param->type;
		aggs[number] = param->agg;
	}

	p32_layout_call(count, types, (const struct ir_agg *const *)aggs, count, 0, func->ret_type, func->ret_agg, isel->arena, layout);

	/* A variable argument function keeps the argument registers in a save area of the frame, whose address va_start puts in the list. */
	if (func->variadic) {
		state->save_slot = (int32_t)cg_slot_new(isel->out, P32_SAVE_AREA_SIZE, 8);
		for (number = 0;
		     number < P32_GPR_ARGUMENTS;
		     number++)
			p32_emit2(isel, PPC_STORE, cg_opd_slot((uint32_t)state->save_slot, (int64_t)(4 * number), 4), p32_reg(PPC_R3 + number));

		for (number = 0;
		     number < P32_FPR_ARGUMENTS;
		     number++)
			p32_emit2(isel, PPC_STFD, cg_opd_slot((uint32_t)state->save_slot, (int64_t)(P32_SAVE_AREA_FPR_OFFSET + 8 * number), 8), cg_opd_reg(PPC_F1 + number, 8));
	}

	/* A result in memory comes with its address in r3; keeps it for the return. */
	if (layout->ret.by_hidden_pointer) {
		isel->hidden_return = p32_new_gpr(isel);
		p32_move(isel, isel->hidden_return, PPC_R3);
	}

	/* Finds out whether any parameter is on the stack, which needs the caller's frame. */
	needs_base = 0;
	for (number = 0;
	     number < count;
	     number++) {
		if (layout->args[number].on_stack)
			needs_base = 1;
	}

	/* A variable argument function that moves r1 finds its unnamed arguments from the caller's stack pointer taken here, since the word at r1 may be overwritten by then. */
	if (func->variadic && func->calls_alloca)
		needs_base = 1;

	base = CG_REG_NONE;
	if (needs_base) {
		base = p32_new_gpr(isel);
		p32_emit2(isel, PPC_LOAD, p32_reg(base), cg_opd_mem(PPC_R1, CG_REG_NONE, 1, 0, 4));
		if (func->variadic && func->calls_alloca)
			state->entry_base = base;
	}

	/* Copies each parameter from its place. */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		loc = &layout->args[number];
		offset = (int64_t)P32_LINKAGE_BYTES + (int64_t)loc->stack_offset;
		pointers[number] = CG_REG_NONE;

		/* An aggregate comes as a pointer to the caller's copy, which is copied into the slot after all the registers are read. */
		if (param->type == IR_BLK) {
			pointers[number] = p32_new_gpr(isel);
			if (loc->on_stack) {
				memory = p32_stack_memory(isel, base, offset, 4);
				p32_emit2(isel, PPC_LOAD, p32_reg(pointers[number]), memory);
			} else
				p32_move(isel, pointers[number], loc->reg);

			continue;
		}

		/* A 64-bit value is two words, the high word first. */
		if (param->type == IR_I64) {
			pair = cg_pair_of(&isel->pairs, param->vreg);
			if (loc->on_stack) {
				memory = p32_stack_memory(isel, base, offset, 4);
				p32_emit2(isel, PPC_LOAD, p32_reg(pair.high), memory);
				memory = p32_stack_memory(isel, base, offset + 4, 4);
				p32_emit2(isel, PPC_LOAD, p32_reg(pair.low), memory);
			} else {
				p32_move(isel, pair.high, loc->reg);
				p32_move(isel, pair.low, loc->reg + 1);
			}

			continue;
		}

		/* A floating value is in a floating register or on the stack. */
		if (param->type == IR_F32 || param->type == IR_F64) {
			size = ir_type_size(param->type);
			first = isel->vreg_map[param->vreg];
			if (loc->on_stack) {
				memory = p32_stack_memory(isel, base, offset, size);
				if (param->type == IR_F32)
					p32_emit2(isel, PPC_LFS, cg_opd_reg(first, size), memory);
				else
					p32_emit2(isel, PPC_LFD, cg_opd_reg(first, size), memory);
			} else {
				p32_emit2(isel, PPC_FMR, cg_opd_reg(first, size), cg_opd_reg(PPC_F0 + loc->reg, size));
			}

			continue;
		}

		/* Any other scalar is one word. */
		first = isel->vreg_map[param->vreg];
		if (loc->on_stack) {
			memory = p32_stack_memory(isel, base, offset, 4);
			p32_emit2(isel, PPC_LOAD, p32_reg(first), memory);
		} else {
			p32_move(isel, first, loc->reg);
		}
	}

	/* An aggregate parameter is rebuilt in its slot; the caller's copy is not ours to keep. */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		if (param->type != IR_BLK)
			continue;

		destination = p32_bind_slot(state, param->slot);
		source = p32_bind(state, P32_SPARE_SOURCE_ADDRESS, pointers[number]);
		p32_run_block_copy(state, &destination, &source, param->agg->size, param->agg->align);
	}

	/* Goes on to the first IR block. */
	p32_jump(isel, isel->block_base);
}

/* Lowers one IR block. */
static void
p32_lower_block(
	struct p32_isel *state,
	const struct ir_block *block)
{
	struct ppc_isel *isel;
	const struct ir_inst *inst;
	const struct ir_inst *next;
	uint32_t inst_count;
	uint32_t inst_number;

	isel = &state->base;

	/* The instructions of this block go to its machine block. */
	isel->current = p32_ir_block(isel, block->index);
	inst_count = ir_inst_count(block);

	/* Lowers the instructions in order; a 64-bit comparison that a branch reads takes the branch with it. */
	for (inst_number = 0;
	     inst_number < inst_count;
	     inst_number++) {
		inst = ir_inst_at(block, inst_number);
		next = NULL;
		if (inst_number + 1 < inst_count)
			next = ir_inst_at(block, inst_number + 1);

		/* The branch after a fused word comparison reads the comparison it follows. */
		if (inst->op != IR_CBR)
			isel->fused_compare = NULL;

		if (p32_pair_branch_fused(state, inst, next)) {
			p32_compare_branch(isel, inst->cond, &inst->a[0], &inst->a[1], p32_ir_block(isel, next->a[1].u.block), p32_ir_block(isel, next->a[2].u.block));
			inst_number++;
			continue;
		}

		/* A comparison of a word that the branch after it reads is left to the branch. */
		if (p32_compare_fused(state, inst, next))
			isel->fused_compare = inst;

		p32_lower_inst(state, inst);
	}
}

/*
 * Tells whether a comparison of 64-bit values and the conditional branch
 * after it become one compare and branch: the branch tests nothing but the
 * comparison's result, and that result has no other use.
 */
static int
p32_pair_branch_fused(
	const struct p32_isel *state,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	/* Only a comparison of 64-bit values fuses here. */
	if (inst->op != IR_ICMP || inst->type != IR_I64)
		return 0;

	return p32_compare_fused(state, inst, next);
}

/*
 * Tells whether a comparison is followed by the one conditional branch that
 * reads its result and nothing else does.
 */
static int
p32_compare_fused(
	const struct p32_isel *state,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	if (next == NULL)
		return 0;

	if (inst->op != IR_ICMP && inst->op != IR_FCMP)
		return 0;

	if (next->op != IR_CBR)
		return 0;

	if (inst->result == 0)
		return 0;

	if (next->a[0].kind != IR_OPD_VREG)
		return 0;

	if (next->a[0].u.vreg != inst->result)
		return 0;

	/* Nothing else may read the result, since no register holds it. */
	if (state->base.use_count[inst->result] != 1)
		return 0;

	/* Succeeded: one compare and branch. */
	return 1;
}

/* Lowers one IR instruction. */
static void
p32_lower_inst(
	struct p32_isel *state,
	const struct ir_inst *inst)
{
	struct ppc_isel *isel;

	isel = &state->base;

	/* Lowers the instruction by its operation. */
	switch (inst->op) {
	case IR_COPY:
		p32_lower_copy(state, inst);
		break;

	case IR_CONST:
		if (inst->type == IR_I64)
			p32_isel_pair(isel, inst);
		else if (inst->type == IR_F32 || inst->type == IR_F64)
			ppc_isel_fp_op(isel, inst);
		else
			ppc_isel_word_op(isel, inst);
		break;

	case IR_SLOTADDR:
		p32_lower_slot_address(state, inst);
		break;

	case IR_GLOBALADDR:
		p32_isel_address(isel, inst);
		break;

	case IR_ADD:
	case IR_SUB:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_NEG:
	case IR_NOT:
	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
		if (inst->type == IR_I64)
			p32_isel_pair(isel, inst);
		else
			ppc_isel_word_op(isel, inst);
		break;

	case IR_MUL:
	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
		/* A 64-bit one is a library call by now, so this is a word operation. */
		ppc_isel_word_op(isel, inst);
		break;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_FNEG:
	case IR_FCMP:
	case IR_FPEXT:
	case IR_FPTRUNC:
		ppc_isel_fp_op(isel, inst);
		break;

	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
		p32_fp_convert(isel, inst);
		break;

	case IR_ICMP:
		if (inst->type == IR_I64)
			p32_isel_pair(isel, inst);
		else
			ppc_isel_word_op(isel, inst);
		break;

	case IR_SEXT:
	case IR_ZEXT:
		if (inst->type == IR_I64)
			p32_isel_pair(isel, inst);
		else
			ppc_isel_word_op(isel, inst);
		break;

	case IR_TRUNC:
		if (inst->from_type == IR_I64)
			p32_isel_pair(isel, inst);
		else
			ppc_isel_word_op(isel, inst);
		break;

	case IR_LOAD:
	case IR_STORE:
		if (inst->type == IR_I64)
			p32_isel_pair(isel, inst);
		else
			ppc_isel_load_store(isel, inst);
		break;

	case IR_MEMCPY:
	case IR_MEMSET:
		ppc_isel_load_store(isel, inst);
		break;

	case IR_CALL:
		p32_isel_call(isel, inst);
		break;

	case IR_VASTART:
		p32_lower_vastart(state, inst);
		break;

	case IR_VAARG:
		p32_lower_vaarg(state, inst);
		break;

	case IR_ALLOCA:
		p32_lower_alloca(state, inst);
		break;

	case IR_STACKSAVE:
		p32_lower_stacksave(state, inst);
		break;

	case IR_STACKRESTORE:
		p32_lower_stackrestore(state, inst);
		break;

	case IR_FRAMEADDR:
	case IR_RETADDR:
		zc_error(state->base.diag, &inst->loc, "%s is not supported on this target",
			inst->op == IR_FRAMEADDR ? "__builtin_frame_address" : "__builtin_return_address");
		break;

	case IR_VACOPY:
		/* The two va_list objects are structures of 12 bytes. */
		p32_run_block_copy(state, &inst->a[0], &inst->a[1], P32_VA_LIST_SIZE, 4);
		break;

	case IR_VAEND:
		/* The argument area needs no release. */
		break;

	case IR_BR:
	case IR_CBR:
	case IR_UNREACHABLE:
		ppc_isel_branch(isel, inst);
		break;

	case IR_RET:
		p32_lower_return(state, inst);
		break;

	case IR_SWITCH:
		p32_lower_switch(state, inst);
		break;

	case IR_ATOMIC_LOAD:
	case IR_ATOMIC_STORE:
	case IR_ATOMIC_RMW:
	case IR_CMPXCHG:
	case IR_FENCE:
		ppc_isel_atomic(isel, inst);
		break;

	default:
		p32_lower_unsupported(state, inst);
		break;
	}

}

/* Lowers a copy: a pair, a floating register or a word. */
static void
p32_lower_copy(
	struct p32_isel *state,
	const struct ir_inst *inst)
{
	struct ppc_isel *isel;
	unsigned size;

	isel = &state->base;

	/* A 64-bit value is copied in halves. */
	if (inst->type == IR_I64) {
		p32_isel_pair(isel, inst);
		return;
	}

	/* A floating register is copied whole. */
	if (inst->type == IR_F32 || inst->type == IR_F64) {
		if (inst->a[0].kind != IR_OPD_VREG)
			zc_internal_error(__FILE__, __LINE__, "copy of a floating operand that is no register");

		size = ir_type_size(inst->type);
		p32_emit2(isel, PPC_FMR, cg_opd_reg(isel->vreg_map[inst->result], size), cg_opd_reg(isel->vreg_map[inst->a[0].u.vreg], size));
		return;
	}

	ppc_isel_word_op(isel, inst);
}

/* Lowers the address of a slot: nothing when it is folded into its access, else the address in a register. */
static void
p32_lower_slot_address(
	struct p32_isel *state,
	const struct ir_inst *inst)
{
	struct ppc_isel *isel;

	isel = &state->base;

	/* An address folded into its load or store makes no instruction. */
	if (isel->folded_address[inst->result] != NULL)
		return;

	p32_emit2(isel, PPC_ADDI, p32_reg(isel->vreg_map[inst->result]), cg_opd_slot((uint32_t)isel->slot_map[inst->slot], 0, 4));
}

/* Lowers a return: an aggregate and a constant of 64 bits here, anything else by the core. */
static void
p32_lower_return(
	struct p32_isel *state,
	const struct ir_inst *inst)
{
	struct ppc_isel *isel;
	const struct ir_func *func;

	isel = &state->base;
	func = isel->func;

	if (func->ret_type == IR_BLK) {
		p32_lower_aggregate_return(state, inst);
		return;
	}

	/* A 64-bit constant is made straight in r3 and r4. */
	if (func->ret_type == IR_I64 && inst->a[0].kind == IR_OPD_IMM) {
		p32_run_constant(state, PPC_R3, (uint32_t)(inst->a[0].u.imm >> 32));
		p32_run_constant(state, PPC_R4, (uint32_t)(inst->a[0].u.imm & 0xffffffffU));
		p32_emit1(isel, PPC_BLR, p32_imm(3));
		return;
	}

	ppc_isel_branch(isel, inst);
}

/*
 * Lowers the return of an aggregate: a large one is copied to the buffer
 * whose address came in r3, a small one is loaded into r3 and r4 as if it
 * were in a doubleword of memory.
 */
static void
p32_lower_aggregate_return(
	struct p32_isel *state,
	const struct ir_inst *inst)
{
	struct ppc_isel *isel;
	const struct ir_agg *agg;
	struct ir_operand address;
	struct ir_operand destination;
	cg_reg first;
	cg_reg second;
	unsigned count;
	unsigned mask;

	isel = &state->base;
	agg = isel->func->ret_agg;
	address = p32_address_operand(state, &inst->a[0]);

	/* A large result is copied to the caller's buffer, and its address is returned too. */
	if (isel->params.p32.ret.by_hidden_pointer) {
		destination = p32_bind(state, P32_SPARE_DEST_ADDRESS, isel->hidden_return);
		p32_run_block_copy(state, &destination, &address, agg->size, agg->align);
		p32_move(isel, PPC_R3, isel->hidden_return);
		p32_emit1(isel, PPC_BLR, p32_imm(1));
		return;
	}

	/* A small one is its first word in r3 and, past four bytes, its second in r4. */
	mask = 0;
	if (agg->size > 0) {
		count = (unsigned)agg->size;
		if (count > 4)
			count = 4;

		first = p32_load_packed(state, &address, 0, count, agg->align);
		p32_move(isel, PPC_R3, first);
		mask = 1;
	}

	if (agg->size > 4) {
		second = p32_load_packed(state, &address, 4, (unsigned)agg->size - 4, agg->align);
		p32_move(isel, PPC_R4, second);
		mask = 3;
	}

	p32_emit1(isel, PPC_BLR, p32_imm((int64_t)mask));
}

/* Lowers a switch: on a 64-bit value a chain, on anything else the core's table or chain. */
static void
p32_lower_switch(
	struct p32_isel *state,
	const struct ir_inst *inst)
{
	if (inst->type == IR_I64) {
		p32_lower_pair_switch(state, inst);
		return;
	}

	ppc_isel_switch(&state->base, inst);
}

/* Lowers a switch on a 64-bit value as a chain of equality compares, each in a block of its own. */
static void
p32_lower_pair_switch(
	struct p32_isel *state,
	const struct ir_inst *inst)
{
	struct ppc_isel *isel;
	const struct ir_switch *table;
	struct p32_wide value;
	struct p32_wide wanted;
	uint64_t target;
	cg_reg difference;
	uint32_t next;
	unsigned number;

	isel = &state->base;
	table = inst->switch_table;

	/* A switch on a constant goes to the one block that matches. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		target = table->default_block;
		for (number = 0;
		     number < table->case_count;
		     number++) {
			if (table->cases[number].value == inst->a[0].u.imm)
				target = table->cases[number].block;
		}

		p32_jump(isel, p32_ir_block(isel, (uint32_t)target));
		return;
	}

	/* Each case compares the value with its constant; a match goes to the case's block. */
	value = p32_wide_of(isel, &inst->a[0]);
	for (number = 0;
	     number < table->case_count;
	     number++) {
		wanted.is_constant = 1;
		wanted.value = table->cases[number].value;
		wanted.low = CG_REG_NONE;
		wanted.high = CG_REG_NONE;
		difference = p32_pair_difference(isel, &value, &wanted);
		p32_emit2(isel, PPC_CMPI, p32_reg(difference), p32_imm(0));
		p32_branch(isel, PPC_CC_EQ, p32_ir_block(isel, table->cases[number].block));

		next = p32_new_block(isel);
		p32_jump(isel, next);
		isel->current = next;
	}

	/* Nothing matched. */
	p32_jump(isel, p32_ir_block(isel, table->default_block));
}

/*
 * Lowers a stack allocation: the size rounded up to 16 is taken from r1 with the back chain
 * copied to the new r1, and the block starts above the outgoing arguments.
 *
 * The block is above the header and the outgoing area of the new r1, where the frame layout
 * adds their size to ALLOCA_ADDR, so a call after the allocation cannot overwrite it.  The block
 * may cover the header of the frame r1 had, so only the word at the new r1 is a back chain.
 */
static void
p32_lower_alloca(
	struct p32_isel *state,
	const struct ir_inst *inst)
{
	struct ppc_isel *isel;
	cg_reg result;
	cg_reg total;
	cg_reg size_reg;
	cg_reg back_chain;
	uint64_t extra;
	unsigned align;
	unsigned bits;

	isel = &state->base;
	result = isel->vreg_map[inst->result];
	align = inst->align;
	if (align == 0)
		align = 1;

	/* A block aligned more than the stack is over-allocated and its address rounded up. */
	extra = 0;
	if (align > 16)
		extra = align;

	/* A constant size is rounded up now, any other by adding 15 and clearing the low four bits. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		total = ppc_isel_constant(isel, cg_align_up((uint64_t)inst->a[0].u.imm + extra, 16) & 0xFFFFFFFFUL, 4);
	} else {
		size_reg = p32_value(isel, &inst->a[0]);
		total = p32_new_gpr(isel);
		p32_add_constant(isel, total, size_reg, (int64_t)(15 + extra));
		p32_emit4(isel, PPC_RLWINM, p32_reg(total), p32_reg(total), p32_imm(0), p32_imm(27));
	}

	/* Moves r1 down by the size, and writes the back chain at the new r1. */
	back_chain = p32_new_gpr(isel);
	p32_emit2(isel, PPC_LOAD, p32_reg(back_chain), cg_opd_mem(PPC_R1, CG_REG_NONE, 1, 0, 4));
	p32_emit3(isel, PPC_SUBF, p32_reg(PPC_R1), p32_reg(total), p32_reg(PPC_R1));
	p32_emit2(isel, PPC_STORE, cg_opd_mem(PPC_R1, CG_REG_NONE, 1, 0, 4), p32_reg(back_chain));

	/* The block starts above the outgoing arguments of the frame, where the frame layout adds their size. */
	p32_emit1(isel, PPC_ALLOCA_ADDR, p32_reg(result));
	if (align > 16) {
		p32_add_constant(isel, result, result, (int64_t)(align - 1));
		bits = 0;
		while (((unsigned)1 << bits) < align)
			bits++;

		p32_emit4(isel, PPC_RLWINM, p32_reg(result), p32_reg(result), p32_imm(0), p32_imm(31 - (int64_t)bits));
	}

	/* The frame is addressed from r31 because r1 moves. */
	isel->out->needs_frame_pointer = 1;
	isel->has_alloca = 1;
}

/* Lowers the save of the stack position: r1 as it is. */
static void
p32_lower_stacksave(
	struct p32_isel *state,
	const struct ir_inst *inst)
{
	struct ppc_isel *isel;

	/* The position is r1 itself. */
	isel = &state->base;
	p32_move(isel, isel->vreg_map[inst->result], PPC_R1);
	isel->out->needs_frame_pointer = 1;
	isel->has_alloca = 1;
}

/* Lowers the restore of a stack position: r1 is set back to it, which frees the blocks allocated since. */
static void
p32_lower_stackrestore(
	struct p32_isel *state,
	const struct ir_inst *inst)
{
	struct ppc_isel *isel;
	cg_reg position;

	isel = &state->base;
	position = p32_value(isel, &inst->a[0]);
	p32_move(isel, PPC_R1, position);
	isel->out->needs_frame_pointer = 1;
	isel->has_alloca = 1;
}

/* Reports an operation this lowering has no form for. */
static void
p32_lower_unsupported(
	struct p32_isel *state,
	const struct ir_inst *inst)
{
	/* Names the operation and the function, so that the report says what to rewrite. */
	zc_error(state->base.diag, &inst->loc, "%s: ppc32 has no lowering for the operation %s", state->base.out->name, ir_op_name(inst->op));
}

/* Lowers an add or a subtract of 64-bit values: a carry chain from the low word to the high one. */
static void
p32_pair_add_sub(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_pair destination;
	struct cg_pair left;
	struct cg_pair right;

	destination = cg_pair_of(&isel->pairs, inst->result);
	left = p32_pair_source(isel, &inst->a[0]);
	right = p32_pair_source(isel, &inst->a[1]);

	/* An add carries out of the low word into the high word. */
	if (inst->op == IR_ADD) {
		p32_emit3(isel, PPC_ADDC, p32_reg(destination.low), p32_reg(left.low), p32_reg(right.low));
		p32_emit3(isel, PPC_ADDE, p32_reg(destination.high), p32_reg(left.high), p32_reg(right.high));
		return;
	}

	/* A subtract borrows the same way; subfc and subfe take the subtrahend first. */
	p32_emit3(isel, PPC_SUBFC, p32_reg(destination.low), p32_reg(right.low), p32_reg(left.low));
	p32_emit3(isel, PPC_SUBFE, p32_reg(destination.high), p32_reg(right.high), p32_reg(left.high));
}

/* Lowers a negation of a 64-bit value: 0 less the low word, then the high word complemented plus the carry. */
static void
p32_pair_negate(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_pair destination;
	struct cg_pair source;

	destination = cg_pair_of(&isel->pairs, inst->result);
	source = p32_pair_source(isel, &inst->a[0]);

	p32_emit3(isel, PPC_SUBFIC, p32_reg(destination.low), p32_reg(source.low), p32_imm(0));
	p32_emit2(isel, PPC_SUBFZE, p32_reg(destination.high), p32_reg(source.high));
}

/* Lowers and, or, xor and not of 64-bit values: each half by the core, which picks the immediate forms. */
static void
p32_pair_logic(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct p32_isel *state;
	struct cg_pair destination;
	struct ir_operand first;
	struct ir_operand second;
	int high;

	state = p32_state(isel);
	destination = cg_pair_of(&isel->pairs, inst->result);

	/* The low half first, then the high half; the halves are independent. */
	for (high = 0;
	     high < 2;
	     high++) {
		first = p32_half(state, P32_SPARE_FIRST, &inst->a[0], high);
		if (inst->op == IR_NOT) {
			p32_run_word(state, IR_NOT, IR_I32, high ? destination.high : destination.low, &first, NULL);
		} else {
			second = p32_half(state, P32_SPARE_SECOND, &inst->a[1], high);
			p32_run_word(state, inst->op, IR_I32, high ? destination.high : destination.low, &first, &second);
		}
	}
}

/*
 * Lowers a shift of a 64-bit value by a constant count.
 *
 * A count below 32 moves bits between the halves with rotate-and-mask
 * instructions; a count of 32 or more moves one half to the other and fills
 * the vacated one with zero or with the sign.  A count of 64 or more is taken
 * modulo 64, as a shift in the hardware's own form would do.
 */
static void
p32_pair_shift(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_pair destination;
	struct cg_pair source;
	unsigned count;

	destination = cg_pair_of(&isel->pairs, inst->result);
	source = p32_pair_source(isel, &inst->a[0]);

	if (inst->a[1].kind != IR_OPD_IMM)
		zc_internal_error(__FILE__, __LINE__, "64-bit shift by a count that is no constant");

	count = (unsigned)(inst->a[1].u.imm & 63U);

	/* A shift by nothing is a copy. */
	if (count == 0) {
		p32_move(isel, destination.low, source.low);
		p32_move(isel, destination.high, source.high);
		return;
	}

	if (inst->op == IR_SHL) {
		if (count < 32) {
			/* high = (high << count) | (low >> (32 - count)), low = low << count. */
			p32_emit4(isel, PPC_RLWINM, p32_reg(destination.high), p32_reg(source.high), p32_imm((int64_t)count), p32_imm((int64_t)(31 - count)));
			p32_emit4(isel, PPC_RLWIMI, p32_reg(destination.high), p32_reg(source.low), p32_imm((int64_t)count), p32_imm((int64_t)(((32 - count) << 8) | 31U)));
			p32_emit4(isel, PPC_RLWINM, p32_reg(destination.low), p32_reg(source.low), p32_imm((int64_t)count), p32_imm((int64_t)(31 - count)));
		} else if (count == 32) {
			p32_move(isel, destination.high, source.low);
			p32_load_small(isel, destination.low, 0);
		} else {
			p32_emit4(isel, PPC_RLWINM, p32_reg(destination.high), p32_reg(source.low), p32_imm((int64_t)(count - 32)), p32_imm((int64_t)(63 - count)));
			p32_load_small(isel, destination.low, 0);
		}

		return;
	}

	if (inst->op == IR_LSHR) {
		if (count < 32) {
			/* low = (low >> count) | (high << (32 - count)), high = high >> count. */
			p32_emit4(isel, PPC_RLWINM, p32_reg(destination.low), p32_reg(source.low), p32_imm((int64_t)(32 - count)), p32_imm((int64_t)((count << 8) | 31U)));
			p32_emit4(isel, PPC_RLWIMI, p32_reg(destination.low), p32_reg(source.high), p32_imm((int64_t)(32 - count)), p32_imm((int64_t)(count - 1)));
			p32_emit4(isel, PPC_RLWINM, p32_reg(destination.high), p32_reg(source.high), p32_imm((int64_t)(32 - count)), p32_imm((int64_t)((count << 8) | 31U)));
		} else if (count == 32) {
			p32_move(isel, destination.low, source.high);
			p32_load_small(isel, destination.high, 0);
		} else {
			p32_emit4(isel, PPC_RLWINM, p32_reg(destination.low), p32_reg(source.high), p32_imm((int64_t)(64 - count)), p32_imm((int64_t)(((count - 32) << 8) | 31U)));
			p32_load_small(isel, destination.high, 0);
		}

		return;
	}

	/* An arithmetic shift right fills with the sign. */
	if (count < 32) {
		p32_emit4(isel, PPC_RLWINM, p32_reg(destination.low), p32_reg(source.low), p32_imm((int64_t)(32 - count)), p32_imm((int64_t)((count << 8) | 31U)));
		p32_emit4(isel, PPC_RLWIMI, p32_reg(destination.low), p32_reg(source.high), p32_imm((int64_t)(32 - count)), p32_imm((int64_t)(count - 1)));
		p32_emit3(isel, PPC_SRAI, p32_reg(destination.high), p32_reg(source.high), p32_imm((int64_t)count));
	} else if (count == 32) {
		p32_move(isel, destination.low, source.high);
		p32_emit3(isel, PPC_SRAI, p32_reg(destination.high), p32_reg(source.high), p32_imm(31));
	} else {
		p32_emit3(isel, PPC_SRAI, p32_reg(destination.low), p32_reg(source.high), p32_imm((int64_t)(count - 32)));
		p32_emit3(isel, PPC_SRAI, p32_reg(destination.high), p32_reg(source.high), p32_imm(31));
	}
}

/* Lowers a sign or a zero extension to 64 bits: the low word is the value extended to a word, the high word its sign or zero. */
static void
p32_pair_extend(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct p32_isel *state;
	struct cg_pair destination;
	struct ir_operand source;
	cg_reg word;

	state = p32_state(isel);
	destination = cg_pair_of(&isel->pairs, inst->result);

	/* A byte or a half is extended to a word by the core; a word is the low word itself. */
	if (inst->from_type == IR_I32) {
		word = p32_value(isel, &inst->a[0]);
		p32_move(isel, destination.low, word);
	} else {
		source = inst->a[0];
		p32_run_convert(state, inst->op, inst->from_type, destination.low, &source);
	}

	/* The high word is the sign of the low word, or zero. */
	if (inst->op == IR_SEXT)
		p32_emit3(isel, PPC_SRAI, p32_reg(destination.high), p32_reg(destination.low), p32_imm(31));
	else
		p32_load_small(isel, destination.high, 0);
}

/* Lowers a truncation of a 64-bit value: the low word, whose upper bits a narrow result never reads. */
static void
p32_pair_truncate(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_pair source;

	source = p32_pair_source(isel, &inst->a[0]);
	p32_move(isel, isel->vreg_map[inst->result], source.low);
}

/* Lowers the copy of a 64-bit value: each half. */
static void
p32_pair_copy(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct p32_isel *state;
	struct cg_pair destination;
	struct ir_operand source;

	state = p32_state(isel);
	destination = cg_pair_of(&isel->pairs, inst->result);

	/* Each half is copied by the core, which makes a constant in one or two instructions. */
	source = p32_half(state, P32_SPARE_FIRST, &inst->a[0], 0);
	p32_run_word(state, IR_COPY, IR_I32, destination.low, &source, NULL);
	source = p32_half(state, P32_SPARE_FIRST, &inst->a[0], 1);
	p32_run_word(state, IR_COPY, IR_I32, destination.high, &source, NULL);
}

/* Lowers a constant of 64 bits: each half. */
static void
p32_pair_constant(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct p32_isel *state;
	struct cg_pair destination;

	state = p32_state(isel);
	destination = cg_pair_of(&isel->pairs, inst->result);

	p32_run_constant(state, destination.low, (uint32_t)(inst->imm_low & 0xffffffffU));
	p32_run_constant(state, destination.high, (uint32_t)(inst->imm_low >> 32));
}

/* Lowers a load or a store of 64 bits: two words, the high word at the lower address. */
static void
p32_pair_memory(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct p32_isel *state;
	struct cg_pair pair;
	struct ir_operand address;
	struct ir_operand value;

	state = p32_state(isel);
	address = p32_address_operand(state, &inst->a[0]);

	if (inst->op == IR_LOAD) {
		pair = cg_pair_of(&isel->pairs, inst->result);
		p32_run_memory(state, IR_LOAD, IR_I32, pair.high, &address, inst->offset, NULL);
		p32_run_memory(state, IR_LOAD, IR_I32, pair.low, &address, inst->offset + 4, NULL);
		return;
	}

	/* The value to store is the pair of a register or two constants. */
	value = p32_half(state, P32_SPARE_FIRST, &inst->a[1], 1);
	p32_run_memory(state, IR_STORE, IR_I32, CG_REG_NONE, &address, inst->offset, &value);
	value = p32_half(state, P32_SPARE_FIRST, &inst->a[1], 0);
	p32_run_memory(state, IR_STORE, IR_I32, CG_REG_NONE, &address, inst->offset + 4, &value);
}

/* Returns a 64-bit operand as the registers of a pair or as a constant. */
static struct p32_wide
p32_wide_of(
	struct ppc_isel *isel,
	const struct ir_operand *operand)
{
	struct p32_wide wide;
	struct cg_pair pair;

	memset(&wide, 0, sizeof(wide));
	if (operand->kind == IR_OPD_IMM) {
		wide.is_constant = 1;
		wide.value = operand->u.imm;
		return wide;
	}

	if (operand->kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "64-bit operand that is no value");

	pair = cg_pair_of(&isel->pairs, operand->u.vreg);
	wide.low = pair.low;
	wide.high = pair.high;

	/* Succeeded: the registers. */
	return wide;
}

/* Puts the halves of a constant operand in registers. */
static void
p32_wide_materialize(
	struct ppc_isel *isel,
	struct p32_wide *wide)
{
	if (!wide->is_constant)
		return;

	wide->low = ppc_isel_constant(isel, wide->value & 0xffffffffU, 4);
	wide->high = ppc_isel_constant(isel, wide->value >> 32, 4);
	wide->is_constant = 0;
}

/*
 * Makes a register that is zero exactly when two 64-bit values are equal:
 * the or of the xor of the low words and the xor of the high words.  The left
 * value is a register pair; the right one may be a constant.
 */
static cg_reg
p32_pair_difference(
	struct ppc_isel *isel,
	struct p32_wide *left,
	const struct p32_wide *right)
{
	struct p32_isel *state;
	struct ir_operand first;
	struct ir_operand second;
	cg_reg low;
	cg_reg high;
	cg_reg difference;

	state = p32_state(isel);
	difference = p32_new_gpr(isel);

	/* A comparison with zero needs no xor. */
	if (right->is_constant && right->value == 0) {
		p32_emit3(isel, PPC_OR, p32_reg(difference), p32_reg(left->low), p32_reg(left->high));
		return difference;
	}

	/* The xor of each pair of words; a constant word is an immediate for the core to place. */
	low = p32_new_gpr(isel);
	high = p32_new_gpr(isel);
	first = p32_bind(state, P32_SPARE_FIRST, left->low);
	if (right->is_constant) {
		second = ir_opd_imm(right->value & 0xffffffffU);
	} else {
		second = p32_bind(state, P32_SPARE_SECOND, right->low);
	}

	p32_run_word(state, IR_XOR, IR_I32, low, &first, &second);

	first = p32_bind(state, P32_SPARE_FIRST, left->high);
	if (right->is_constant) {
		second = ir_opd_imm(right->value >> 32);
	} else {
		second = p32_bind(state, P32_SPARE_SECOND, right->high);
	}

	p32_run_word(state, IR_XOR, IR_I32, high, &first, &second);
	p32_emit3(isel, PPC_OR, p32_reg(difference), p32_reg(low), p32_reg(high));

	/* Succeeded: zero when the values are equal. */
	return difference;
}

/* Compares one word of the left value with the same word of the other, as signed or as unsigned numbers, by an immediate when the other is a constant that fits. */
static void
p32_compare_half(
	struct ppc_isel *isel,
	cg_reg value,
	const struct p32_wide *other,
	int high,
	int is_signed)
{
	cg_reg word;
	cg_reg constant;
	uint32_t bits;
	int64_t signed_value;

	/* Two registers. */
	if (!other->is_constant) {
		word = other->low;
		if (high)
			word = other->high;

		if (is_signed)
			p32_emit2(isel, PPC_CMP, p32_reg(value), p32_reg(word));
		else
			p32_emit2(isel, PPC_CMPL, p32_reg(value), p32_reg(word));

		return;
	}

	/* A constant is an immediate when it fits the field of the form. */
	bits = (uint32_t)(other->value & 0xffffffffU);
	if (high)
		bits = (uint32_t)(other->value >> 32);

	signed_value = p32_sext32(bits);
	if (is_signed && signed_value >= -32768 && signed_value <= 32767) {
		p32_emit2(isel, PPC_CMPI, p32_reg(value), p32_imm(signed_value));
		return;
	}

	if (!is_signed && bits <= 0xffffU) {
		p32_emit2(isel, PPC_CMPLI, p32_reg(value), p32_imm((int64_t)bits));
		return;
	}

	/* Any other constant is made in a register. */
	constant = ppc_isel_constant(isel, bits, 4);
	if (is_signed)
		p32_emit2(isel, PPC_CMP, p32_reg(value), p32_reg(constant));
	else
		p32_emit2(isel, PPC_CMPL, p32_reg(value), p32_reg(constant));
}

/*
 * Compares two 64-bit values and branches to one of two blocks.
 *
 * Equality is one compare of the or of the xors.  An order compares the high
 * words (as signed numbers for a signed condition), decides by them unless
 * they are equal, and then compares the low words as unsigned numbers in a
 * block of its own.
 */
static void
p32_compare_branch(
	struct ppc_isel *isel,
	enum ir_cond condition,
	const struct ir_operand *first,
	const struct ir_operand *second,
	uint32_t true_block,
	uint32_t false_block)
{
	struct p32_wide left;
	struct p32_wide right;
	struct p32_wide swap;
	cg_reg difference;
	uint32_t low_block;
	enum ppc_cond decided_true;
	enum ppc_cond decided_false;
	enum ppc_cond low_condition;
	int is_signed;
	int is_less;
	int or_equal;

	left = p32_wide_of(isel, first);
	right = p32_wide_of(isel, second);

	/* A constant goes second, which swaps the sense of the condition. */
	if (left.is_constant && !right.is_constant) {
		swap = left;
		left = right;
		right = swap;
		switch (condition) {
		case IR_SLT: condition = IR_SGT; break;
		case IR_SLE: condition = IR_SGE; break;
		case IR_SGT: condition = IR_SLT; break;
		case IR_SGE: condition = IR_SLE; break;
		case IR_ULT: condition = IR_UGT; break;
		case IR_ULE: condition = IR_UGE; break;
		case IR_UGT: condition = IR_ULT; break;
		case IR_UGE: condition = IR_ULE; break;
		default: break;
		}
	}

	/* Two constants are compared in registers. */
	p32_wide_materialize(isel, &left);

	/* Equality: zero when equal. */
	if (condition == IR_EQ || condition == IR_NE) {
		difference = p32_pair_difference(isel, &left, &right);
		p32_emit2(isel, PPC_CMPI, p32_reg(difference), p32_imm(0));
		if (condition == IR_EQ)
			p32_branch(isel, PPC_CC_EQ, true_block);
		else
			p32_branch(isel, PPC_CC_NE, true_block);

		p32_jump(isel, false_block);
		return;
	}

	is_signed = (condition == IR_SLT || condition == IR_SLE || condition == IR_SGT || condition == IR_SGE);
	is_less = (condition == IR_SLT || condition == IR_SLE || condition == IR_ULT || condition == IR_ULE);
	or_equal = (condition == IR_SLE || condition == IR_SGE || condition == IR_ULE || condition == IR_UGE);

	/* The high words decide unless they are equal: a less order is true when the left is less and false when it is greater. */
	decided_true = PPC_CC_GT;
	decided_false = PPC_CC_LT;
	low_condition = or_equal ? PPC_CC_GE : PPC_CC_GT;
	if (is_less) {
		decided_true = PPC_CC_LT;
		decided_false = PPC_CC_GT;
		low_condition = or_equal ? PPC_CC_LE : PPC_CC_LT;
	}

	low_block = p32_new_block(isel);
	p32_compare_half(isel, left.high, &right, 1, is_signed);
	p32_branch(isel, decided_true, true_block);
	p32_branch(isel, decided_false, false_block);
	p32_jump(isel, low_block);

	/* Equal high words: the low words, always as unsigned numbers. */
	isel->current = low_block;
	p32_compare_half(isel, left.low, &right, 0, 0);
	p32_branch(isel, low_condition, true_block);
	p32_jump(isel, false_block);
}

/* Lowers a comparison of 64-bit values whose result is a value: the arms of the comparison each set the result and join. */
static void
p32_pair_compare_value(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg difference;
	struct p32_wide left;
	struct p32_wide right;
	struct p32_wide swap;
	uint32_t true_block;
	uint32_t false_block;
	uint32_t join;

	result = isel->vreg_map[inst->result];

	/* Equality and inequality need no blocks: a compare of the difference and a set. */
	if (inst->cond == IR_EQ || inst->cond == IR_NE) {
		left = p32_wide_of(isel, &inst->a[0]);
		right = p32_wide_of(isel, &inst->a[1]);

		/* A constant goes second; the two are interchangeable for equality. */
		if (left.is_constant && !right.is_constant) {
			swap = left;
			left = right;
			right = swap;
		}

		p32_wide_materialize(isel, &left);
		difference = p32_pair_difference(isel, &left, &right);
		p32_emit2(isel, PPC_CMPI, p32_reg(difference), p32_imm(0));
		p32_emit3(isel, PPC_SETCC, p32_reg(result), p32_imm(0), p32_imm(inst->cond == IR_EQ ? PPC_CC_EQ : PPC_CC_NE));
		return;
	}

	/* An order branches to two blocks that set 1 and 0 and join. */
	true_block = p32_new_block(isel);
	false_block = p32_new_block(isel);
	join = p32_new_block(isel);
	p32_compare_branch(isel, inst->cond, &inst->a[0], &inst->a[1], true_block, false_block);

	isel->current = true_block;
	p32_load_small(isel, result, 1);
	p32_jump(isel, join);

	isel->current = false_block;
	p32_load_small(isel, result, 0);
	p32_jump(isel, join);

	/* The rest of the IR block goes on in the join block. */
	isel->current = join;
}

/*
 * Returns the size of the next piece of a word that is loaded or stored a
 * piece at a time: the widest of 4, 2 and 1 bytes that the bytes left, the
 * alignment of the object and the position in the word allow.
 */
static unsigned
p32_piece_size(
	unsigned position,
	unsigned count,
	unsigned align)
{
	unsigned size;

	size = 4;
	while (size > 1) {
		if (size <= count - position && size <= align && (position % size) == 0)
			break;

		size = size / 2;
	}

	/* Succeeded: 1, 2 or 4. */
	return size;
}

/*
 * Loads count bytes (1 to 4) of memory into the high end of a word, as the
 * first bytes of an aggregate that is returned in r3 or r4 are: the byte at the
 * lowest address is the most significant one and the rest of the word is zero.
 *
 * The bytes are loaded in pieces the alignment allows and shifted into place.
 */
static cg_reg
p32_load_packed(
	struct p32_isel *state,
	const struct ir_operand *address,
	int64_t offset,
	unsigned count,
	unsigned align)
{
	struct ppc_isel *isel;
	enum ir_type type;
	cg_reg word;
	cg_reg piece;
	cg_reg shifted;
	cg_reg joined;
	unsigned position;
	unsigned size;
	unsigned shift;

	isel = &state->base;
	word = CG_REG_NONE;
	position = 0;

	/* Takes the pieces from the lowest address up. */
	while (position < count) {
		size = p32_piece_size(position, count, align);
		type = IR_I8;
		if (size == 2)
			type = IR_I16;
		else if (size == 4)
			type = IR_I32;

		piece = p32_new_gpr(isel);
		p32_run_memory(state, IR_LOAD, type, piece, address, offset + (int64_t)position, NULL);

		/* The piece moves up to where its bytes belong in the word. */
		shift = 32 - 8 * (position + size);
		shifted = piece;
		if (shift != 0) {
			shifted = p32_new_gpr(isel);
			p32_emit4(isel, PPC_RLWINM, p32_reg(shifted), p32_reg(piece), p32_imm((int64_t)shift), p32_imm(31));
		}

		/* The pieces are joined by or. */
		if (word == CG_REG_NONE) {
			word = shifted;
		} else {
			joined = p32_new_gpr(isel);
			p32_emit3(isel, PPC_OR, p32_reg(joined), p32_reg(word), p32_reg(shifted));
			word = joined;
		}

		position += size;
	}

	/* Succeeded: the word. */
	return word;
}

/* Stores count bytes (1 to 4) from the high end of a word to memory, the byte of the highest bits first: the inverse of p32_load_packed. */
static void
p32_store_packed(
	struct p32_isel *state,
	const struct ir_operand *address,
	int64_t offset,
	cg_reg word,
	unsigned count,
	unsigned align)
{
	struct ppc_isel *isel;
	struct ir_operand stored;
	enum ir_type type;
	cg_reg piece;
	unsigned position;
	unsigned size;
	unsigned shift;

	isel = &state->base;
	position = 0;

	/* Takes the pieces from the lowest address up. */
	while (position < count) {
		size = p32_piece_size(position, count, align);
		type = IR_I8;
		if (size == 2)
			type = IR_I16;
		else if (size == 4)
			type = IR_I32;

		/* The piece is moved down to the low bits; a whole word is stored as it is. */
		piece = word;
		if (size != 4) {
			shift = 32 - 8 * (position + size);
			piece = p32_new_gpr(isel);
			p32_emit4(isel, PPC_RLWINM, p32_reg(piece), p32_reg(word), p32_imm((int64_t)((32 - shift) & 31U)), p32_imm((int64_t)(((32 - 8 * size) << 8) | 31U)));
		}

		stored = p32_bind(state, P32_SPARE_FIRST, piece);
		p32_run_memory(state, IR_STORE, type, CG_REG_NONE, address, offset + (int64_t)position, &stored);
		position += size;
	}
}

/* Returns a register that holds a narrow integer argument widened to a word by the signedness of its C type; any other value is returned as it is. */
static cg_reg
p32_extend_narrow(
	struct ppc_isel *isel,
	cg_reg source,
	enum ir_type type,
	enum ir_ext ext)
{
	cg_reg widened;

	/* A word, or a value the caller leaves alone, needs nothing. */
	if (ext == IR_EXT_NONE || type == IR_I32)
		return source;

	widened = p32_new_gpr(isel);
	if (ext == IR_EXT_SIGN) {
		if (type == IR_I8)
			p32_emit2(isel, PPC_EXTSB, p32_reg(widened), p32_reg(source));
		else
			p32_emit2(isel, PPC_EXTSH, p32_reg(widened), p32_reg(source));
	} else {
		if (type == IR_I8)
			p32_emit4(isel, PPC_RLWINM, p32_reg(widened), p32_reg(source), p32_imm(0), p32_imm((24 << 8) | 31));
		else
			p32_emit4(isel, PPC_RLWINM, p32_reg(widened), p32_reg(source), p32_imm(0), p32_imm((16 << 8) | 31));
	}

	/* Succeeded: the widened value. */
	return widened;
}

/*
 * Makes one argument of a call ready: its value in a register (or two), a
 * narrow integer widened, a constant made, an aggregate copied to a slot of the
 * caller whose address is the value.
 */
static void
p32_prepare_argument(
	struct p32_isel *state,
	const struct ir_call_arg *arg,
	struct p32_argument_value *value)
{
	struct ppc_isel *isel;
	struct cg_pair pair;
	struct ir_operand destination;
	struct ir_operand source;
	cg_reg word;
	uint32_t slot;
	uint32_t ir_slot;
	unsigned align;

	isel = &state->base;
	value->first = CG_REG_NONE;
	value->second = CG_REG_NONE;

	switch (arg->type) {
	case IR_BLK:
		/* The callee may change its copy, so the caller makes one in a slot of its own and passes its address. */
		align = arg->agg->abi_align;
		if (align < 4)
			align = 4;

		/* The stack keeps 16 bytes of alignment, which is all the copy can have. */
		if (align > 16)
			align = 16;

		slot = cg_slot_new(isel->out, arg->agg->size, align);
		ir_slot = state->ir_slot_count;
		isel->slot_map[ir_slot] = (int32_t)slot;
		destination = p32_bind_slot(state, ir_slot);
		source = p32_address_operand(state, &arg->value);
		p32_run_block_copy(state, &destination, &source, arg->agg->size, arg->agg->align);
		value->first = p32_new_gpr(isel);
		p32_emit2(isel, PPC_ADDI, p32_reg(value->first), cg_opd_slot(slot, 0, 4));
		break;

	case IR_I8:
	case IR_I16:
	case IR_I32:
		word = p32_value(isel, &arg->value);
		value->first = p32_extend_narrow(isel, word, arg->type, arg->ext);
		break;

	case IR_I64:
		/* The high word first, as the high word is in the lower register. */
		pair = p32_pair_source(isel, &arg->value);
		value->first = pair.high;
		value->second = pair.low;
		break;

	case IR_F32:
	case IR_F64:
		if (arg->value.kind != IR_OPD_VREG)
			zc_internal_error(__FILE__, __LINE__, "floating argument that is no register");

		value->first = isel->vreg_map[arg->value.u.vreg];
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "argument of a type ppc32 does not pass");
		break;
	}
}

/* Puts one prepared argument in the registers or the stack words its place says, and notes which general argument registers it wrote. */
static void
p32_place_argument(
	struct ppc_isel *isel,
	const struct ir_call_arg *arg,
	const struct p32_arg_loc *loc,
	const struct p32_argument_value *value,
	int *defined)
{
	struct cg_operand memory;
	int64_t offset;
	unsigned size;

	offset = (int64_t)P32_LINKAGE_BYTES + (int64_t)loc->stack_offset;

	/* A floating value goes to a floating register or to the stack by its own size. */
	if (arg->type == IR_F32 || arg->type == IR_F64) {
		size = ir_type_size(arg->type);
		if (loc->on_stack) {
			memory = p32_stack_memory(isel, PPC_R1, offset, size);
			if (arg->type == IR_F32)
				p32_emit2(isel, PPC_STFS, memory, cg_opd_reg(value->first, size));
			else
				p32_emit2(isel, PPC_STFD, memory, cg_opd_reg(value->first, size));
		} else {
			p32_emit2(isel, PPC_FMR, cg_opd_reg(PPC_F0 + loc->reg, size), cg_opd_reg(value->first, size));
		}

		return;
	}

	/* A 64-bit value is the high word in the lower register or at the lower address. */
	if (arg->type == IR_I64) {
		if (loc->on_stack) {
			memory = p32_stack_memory(isel, PPC_R1, offset, 4);
			p32_emit2(isel, PPC_STORE, memory, p32_reg(value->first));
			memory = p32_stack_memory(isel, PPC_R1, offset + 4, 4);
			p32_emit2(isel, PPC_STORE, memory, p32_reg(value->second));
		} else {
			p32_move(isel, loc->reg, value->first);
			p32_move(isel, loc->reg + 1, value->second);
			defined[loc->reg - 3] = 1;
			defined[loc->reg - 2] = 1;
		}

		return;
	}

	/* Any other value, and the address of an aggregate, is one word. */
	if (loc->on_stack) {
		memory = p32_stack_memory(isel, PPC_R1, offset, 4);
		p32_emit2(isel, PPC_STORE, memory, p32_reg(value->first));
	} else {
		p32_move(isel, loc->reg, value->first);
		defined[loc->reg - 3] = 1;
	}
}

/* Takes the result of a call from the registers it comes back in. */
static void
p32_take_call_result(
	struct p32_isel *state,
	const struct ir_inst *inst,
	const struct p32_call_layout *layout,
	cg_reg result_address)
{
	struct ppc_isel *isel;
	const struct ir_call *call;
	struct cg_pair pair;
	struct ir_operand address;
	unsigned size;
	unsigned count;
	cg_reg word;

	isel = &state->base;
	call = inst->call;

	/* Nothing comes back from a void function. */
	if (call->ret_type == IR_VOID)
		return;

	/* A small aggregate comes back in r3 and r4 and is stored where the caller wanted it; a large one was written there by the callee. */
	if (call->ret_type == IR_BLK) {
		if (layout->ret.by_hidden_pointer)
			return;

		address = p32_bind(state, P32_SPARE_DEST_ADDRESS, result_address);
		if (call->ret_agg->size > 0) {
			count = (unsigned)call->ret_agg->size;
			if (count > 4)
				count = 4;

			word = p32_new_gpr(isel);
			p32_move(isel, word, PPC_R3);
			p32_store_packed(state, &address, 0, word, count, call->ret_agg->align);
		}

		if (call->ret_agg->size > 4) {
			word = p32_new_gpr(isel);
			p32_move(isel, word, PPC_R4);
			p32_store_packed(state, &address, 4, word, (unsigned)call->ret_agg->size - 4, call->ret_agg->align);
		}

		return;
	}

	/* A value nobody wants needs no copy. */
	if (inst->result == 0)
		return;

	/* A 64-bit value has its high word in r3 and its low word in r4. */
	if (call->ret_type == IR_I64) {
		pair = cg_pair_of(&isel->pairs, inst->result);
		p32_move(isel, pair.high, PPC_R3);
		p32_move(isel, pair.low, PPC_R4);
		return;
	}

	/* A floating value is in f1. */
	if (call->ret_type == IR_F32 || call->ret_type == IR_F64) {
		size = ir_type_size(call->ret_type);
		p32_emit2(isel, PPC_FMR, cg_opd_reg(isel->vreg_map[inst->result], size), cg_opd_reg(PPC_F1, size));
		return;
	}

	/* Any other value is in r3. */
	p32_move(isel, isel->vreg_map[inst->result], PPC_R3);
}

/*
 * Lowers the start of a variable argument list: the object gets the number of
 * general and of floating registers the named parameters used, the address of
 * the first stack argument and the address of the save area.
 */
static void
p32_lower_vastart(
	struct p32_isel *state,
	const struct ir_inst *inst)
{
	struct ppc_isel *isel;
	const struct p32_call_layout *layout;
	cg_reg list;
	cg_reg counts;
	cg_reg back_chain;
	cg_reg overflow;
	cg_reg save;

	isel = &state->base;
	layout = &isel->params.p32;
	list = p32_value(isel, &inst->a[0]);

	/* The two indexes and the reserved half are one word: the general index in the first byte, the floating one in the second. */
	counts = ppc_isel_constant(isel, (uint64_t)((layout->gpr_used << 24) | (layout->fpr_used << 16)), 4);
	p32_emit2(isel, PPC_STORE, cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_GPR_OFFSET, 4), p32_reg(counts));

	/* The first stack argument is after the named ones in the caller's parameter area, found through the back chain (or the value the entry kept). */
	back_chain = state->entry_base;
	if (back_chain == CG_REG_NONE) {
		back_chain = p32_new_gpr(isel);
		p32_emit2(isel, PPC_LOAD, p32_reg(back_chain), cg_opd_mem(PPC_R1, CG_REG_NONE, 1, 0, 4));
	}

	overflow = p32_new_gpr(isel);
	p32_add_constant(isel, overflow, back_chain, (int64_t)P32_LINKAGE_BYTES + (int64_t)layout->param_bytes);
	p32_emit2(isel, PPC_STORE, cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_OVERFLOW_OFFSET, 4), p32_reg(overflow));

	/* The save area holds r3 to r10 and f1 to f8. */
	if (state->save_slot < 0)
		zc_internal_error(__FILE__, __LINE__, "va_start in a function that is not variadic");

	save = p32_new_gpr(isel);
	p32_emit2(isel, PPC_ADDI, p32_reg(save), cg_opd_slot((uint32_t)state->save_slot, 0, 4));
	p32_emit2(isel, PPC_STORE, cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_SAVE_OFFSET, 4), p32_reg(save));
}

/*
 * Lowers the fetch of the next variable argument.
 *
 * The address of the argument is found in one of two blocks (the register
 * save area the list points to while registers of the class are left, the
 * overflow area after that), which join, and the value is read from the
 * address in the join block.  An aggregate is passed by the address of a
 * copy, so it is read as a word and the block it points to is copied.
 */
static void
p32_lower_vaarg(
	struct p32_isel *state,
	const struct ir_inst *inst)
{
	struct ppc_isel *isel;
	struct cg_pair pair;
	struct ir_operand destination;
	struct ir_operand source;
	cg_reg list;
	cg_reg address;
	cg_reg pointer;
	cg_reg result;
	uint32_t join;
	unsigned size;

	isel = &state->base;
	list = p32_value(isel, &inst->a[0]);
	address = p32_new_gpr(isel);
	join = p32_new_block(isel);

	if (inst->type == IR_F32) {
		zc_error(isel->diag, &inst->loc, "%s: va_arg of a float, which is promoted to a double", isel->out->name);
		return;
	}

	/* Finds the address by the class of the argument. */
	if (inst->type == IR_I64)
		p32_vaarg_pair(state, list, address, join);
	else if (inst->type == IR_F64)
		p32_vaarg_float(state, list, address, join);
	else
		p32_vaarg_word(state, list, address, join);

	/* The rest of the IR block goes on in the join block, where the address is known. */
	isel->current = join;

	if (inst->type == IR_I64) {
		pair = cg_pair_of(&isel->pairs, inst->result);
		p32_emit2(isel, PPC_LOAD, p32_reg(pair.high), cg_opd_mem(address, CG_REG_NONE, 1, 0, 4));
		p32_emit2(isel, PPC_LOAD, p32_reg(pair.low), cg_opd_mem(address, CG_REG_NONE, 1, 4, 4));
		return;
	}

	if (inst->type == IR_F64) {
		size = 8;
		p32_emit2(isel, PPC_LFD, cg_opd_reg(isel->vreg_map[inst->result], size), cg_opd_mem(address, CG_REG_NONE, 1, 0, size));
		return;
	}

	/* An aggregate: the word is the address of the copy the caller made. */
	if (inst->type == IR_BLK) {
		pointer = p32_new_gpr(isel);
		p32_emit2(isel, PPC_LOAD, p32_reg(pointer), cg_opd_mem(address, CG_REG_NONE, 1, 0, 4));
		destination = inst->a[1];
		source = p32_bind(state, P32_SPARE_SOURCE_ADDRESS, pointer);
		p32_run_block_copy(state, &destination, &source, inst->agg->size, inst->agg->align);
		return;
	}

	/* A word, or a narrow integer, which the caller passed widened to a word. */
	result = isel->vreg_map[inst->result];
	p32_emit2(isel, PPC_LOAD, p32_reg(result), cg_opd_mem(address, CG_REG_NONE, 1, 0, 4));
}

/* Makes the address of the next word argument: the next register of the save area the list points to, or the next word of the overflow area. */
static void
p32_vaarg_word(
	struct p32_isel *state,
	cg_reg list,
	cg_reg address,
	uint32_t join)
{
	struct ppc_isel *isel;
	cg_reg index;
	cg_reg scaled;
	cg_reg save;
	cg_reg next;
	cg_reg overflow;
	cg_reg after;
	uint32_t in_registers;
	uint32_t in_memory;

	isel = &state->base;
	in_registers = p32_new_block(isel);
	in_memory = p32_new_block(isel);

	/* The general index is below 8 while registers are left. */
	index = p32_new_gpr(isel);
	p32_emit2(isel, PPC_LOAD, p32_reg(index), cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_GPR_OFFSET, 1));
	p32_emit2(isel, PPC_CMPLI, p32_reg(index), p32_imm(8));
	p32_branch(isel, PPC_CC_LT, in_registers);
	p32_jump(isel, in_memory);

	/* A register: the save area the list points to plus four times the index; the index moves on by one. */
	isel->current = in_registers;
	scaled = p32_new_gpr(isel);
	save = p32_new_gpr(isel);
	next = p32_new_gpr(isel);
	p32_emit4(isel, PPC_RLWINM, p32_reg(scaled), p32_reg(index), p32_imm(2), p32_imm(29));
	p32_emit2(isel, PPC_LOAD, p32_reg(save), cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_SAVE_OFFSET, 4));
	p32_emit3(isel, PPC_ADD, p32_reg(address), p32_reg(save), p32_reg(scaled));
	p32_emit3(isel, PPC_ADDI, p32_reg(next), p32_reg(index), p32_imm(1));
	p32_emit2(isel, PPC_STORE, cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_GPR_OFFSET, 1), p32_reg(next));
	p32_jump(isel, join);

	/* Memory: the overflow pointer, which moves on by a word. */
	isel->current = in_memory;
	overflow = p32_new_gpr(isel);
	after = p32_new_gpr(isel);
	p32_emit2(isel, PPC_LOAD, p32_reg(overflow), cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_OVERFLOW_OFFSET, 4));
	p32_move(isel, address, overflow);
	p32_emit3(isel, PPC_ADDI, p32_reg(after), p32_reg(overflow), p32_imm(4));
	p32_emit2(isel, PPC_STORE, cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_OVERFLOW_OFFSET, 4), p32_reg(after));
	p32_jump(isel, join);
}

/* Makes the address of the next 64-bit argument: an odd-numbered register and the one after it, or the overflow area aligned to 8. */
static void
p32_vaarg_pair(
	struct p32_isel *state,
	cg_reg list,
	cg_reg address,
	uint32_t join)
{
	struct ppc_isel *isel;
	cg_reg index;
	cg_reg rounded;
	cg_reg even;
	cg_reg scaled;
	cg_reg save;
	cg_reg next;
	cg_reg exhausted;
	cg_reg overflow;
	cg_reg up;
	cg_reg aligned;
	cg_reg after;
	uint32_t in_registers;
	uint32_t in_memory;

	isel = &state->base;
	in_registers = p32_new_block(isel);
	in_memory = p32_new_block(isel);

	/* The index is made even, because a pair starts at r3, r5, r7 or r9; a pair fits while the index is below 8. */
	index = p32_new_gpr(isel);
	rounded = p32_new_gpr(isel);
	even = p32_new_gpr(isel);
	p32_emit2(isel, PPC_LOAD, p32_reg(index), cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_GPR_OFFSET, 1));
	p32_emit3(isel, PPC_ADDI, p32_reg(rounded), p32_reg(index), p32_imm(1));
	p32_emit4(isel, PPC_RLWINM, p32_reg(even), p32_reg(rounded), p32_imm(0), p32_imm(30));
	p32_emit2(isel, PPC_CMPLI, p32_reg(even), p32_imm(8));
	p32_branch(isel, PPC_CC_LT, in_registers);
	p32_jump(isel, in_memory);

	/* Registers: the save area the list points to plus four times the index; the index moves on by two. */
	isel->current = in_registers;
	scaled = p32_new_gpr(isel);
	save = p32_new_gpr(isel);
	next = p32_new_gpr(isel);
	p32_emit4(isel, PPC_RLWINM, p32_reg(scaled), p32_reg(even), p32_imm(2), p32_imm(29));
	p32_emit2(isel, PPC_LOAD, p32_reg(save), cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_SAVE_OFFSET, 4));
	p32_emit3(isel, PPC_ADD, p32_reg(address), p32_reg(save), p32_reg(scaled));
	p32_emit3(isel, PPC_ADDI, p32_reg(next), p32_reg(even), p32_imm(2));
	p32_emit2(isel, PPC_STORE, cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_GPR_OFFSET, 1), p32_reg(next));
	p32_jump(isel, join);

	/* Memory: the registers are given up, and the overflow pointer is rounded up to 8 and moves on by 8. */
	isel->current = in_memory;
	exhausted = p32_new_gpr(isel);
	overflow = p32_new_gpr(isel);
	up = p32_new_gpr(isel);
	aligned = p32_new_gpr(isel);
	after = p32_new_gpr(isel);
	p32_load_small(isel, exhausted, 8);
	p32_emit2(isel, PPC_STORE, cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_GPR_OFFSET, 1), p32_reg(exhausted));
	p32_emit2(isel, PPC_LOAD, p32_reg(overflow), cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_OVERFLOW_OFFSET, 4));
	p32_emit3(isel, PPC_ADDI, p32_reg(up), p32_reg(overflow), p32_imm(7));
	p32_emit4(isel, PPC_RLWINM, p32_reg(aligned), p32_reg(up), p32_imm(0), p32_imm(28));
	p32_move(isel, address, aligned);
	p32_emit3(isel, PPC_ADDI, p32_reg(after), p32_reg(aligned), p32_imm(8));
	p32_emit2(isel, PPC_STORE, cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_OVERFLOW_OFFSET, 4), p32_reg(after));
	p32_jump(isel, join);
}

/* Makes the address of the next double argument: the next floating register of the save area the list points to, or the overflow area aligned to 8. */
static void
p32_vaarg_float(
	struct p32_isel *state,
	cg_reg list,
	cg_reg address,
	uint32_t join)
{
	struct ppc_isel *isel;
	cg_reg index;
	cg_reg scaled;
	cg_reg save;
	cg_reg floating;
	cg_reg next;
	cg_reg overflow;
	cg_reg up;
	cg_reg aligned;
	cg_reg after;
	uint32_t in_registers;
	uint32_t in_memory;

	isel = &state->base;
	in_registers = p32_new_block(isel);
	in_memory = p32_new_block(isel);

	/* The floating index is below 8 while registers are left. */
	index = p32_new_gpr(isel);
	p32_emit2(isel, PPC_LOAD, p32_reg(index), cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_FPR_OFFSET, 1));
	p32_emit2(isel, PPC_CMPLI, p32_reg(index), p32_imm(8));
	p32_branch(isel, PPC_CC_LT, in_registers);
	p32_jump(isel, in_memory);

	/* A register: the floating part of the save area the list points to plus eight times the index; the index moves on by one. */
	isel->current = in_registers;
	scaled = p32_new_gpr(isel);
	save = p32_new_gpr(isel);
	floating = p32_new_gpr(isel);
	next = p32_new_gpr(isel);
	p32_emit4(isel, PPC_RLWINM, p32_reg(scaled), p32_reg(index), p32_imm(3), p32_imm(28));
	p32_emit2(isel, PPC_LOAD, p32_reg(save), cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_SAVE_OFFSET, 4));
	p32_emit3(isel, PPC_ADDI, p32_reg(floating), p32_reg(save), p32_imm(P32_SAVE_AREA_FPR_OFFSET));
	p32_emit3(isel, PPC_ADD, p32_reg(address), p32_reg(floating), p32_reg(scaled));
	p32_emit3(isel, PPC_ADDI, p32_reg(next), p32_reg(index), p32_imm(1));
	p32_emit2(isel, PPC_STORE, cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_FPR_OFFSET, 1), p32_reg(next));
	p32_jump(isel, join);

	/* Memory: the overflow pointer, rounded up to 8, moves on by 8. */
	isel->current = in_memory;
	overflow = p32_new_gpr(isel);
	up = p32_new_gpr(isel);
	aligned = p32_new_gpr(isel);
	after = p32_new_gpr(isel);
	p32_emit2(isel, PPC_LOAD, p32_reg(overflow), cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_OVERFLOW_OFFSET, 4));
	p32_emit3(isel, PPC_ADDI, p32_reg(up), p32_reg(overflow), p32_imm(7));
	p32_emit4(isel, PPC_RLWINM, p32_reg(aligned), p32_reg(up), p32_imm(0), p32_imm(28));
	p32_move(isel, address, aligned);
	p32_emit3(isel, PPC_ADDI, p32_reg(after), p32_reg(aligned), p32_imm(8));
	p32_emit2(isel, PPC_STORE, cg_opd_mem(list, CG_REG_NONE, 1, P32_VA_OVERFLOW_OFFSET, 4), p32_reg(after));
	p32_jump(isel, join);
}
