/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for the 64-bit PowerPC (big endian, ELF V2): IR into
 * MIR over virtual registers, over the selection core the two PowerPC
 * targets share.
 *
 * Every function has a global entry, which computes the TOC pointer r2 from
 * the entry address in r12, and a local entry after it.  The two entries are
 * the same fixed text for every function, so they have no MIR instruction:
 * the text output prints them in front of the first block.  Symbols are
 * reached relative to r2: addis of the high half and addi of the low half,
 * which the MIR spells as an ADDIS and an ADDI whose last operand is the
 * symbol (the reference kind CG_REF_PCREL stands for "relative to the TOC
 * pointer").  A direct call is followed by a no-operation word the linker may
 * rewrite into the restore of r2; an indirect call saves r2 in the TOC save
 * word of its frame, takes the target in r12 and the count register, and
 * restores r2 afterwards.
 *
 * The arguments of a call and the parameters of a function are placed by
 * p64_layout_call.  Whatever that layout puts in the parameter save area is
 * written at 32(r1) (the area a call reserves) by the caller, and read by the
 * callee from a frame slot of size zero that stands for the start of the
 * caller's area: the frame layout puts that slot at the frame size plus 32.
 * A call tells the frame layout how big its parameter save area is in bits 8
 * and up of its packed operand.
 *
 * The register classes are the general registers (a spilled value is a
 * doubleword) and the floating-point registers.  r0 is never allocated: it
 * reads as zero in the base of an address and the prologue and the constants
 * use it.  r1 is the stack pointer, r2 the TOC pointer and r13 the thread
 * pointer; none of them is allocated.  r31 is kept as the frame base of a
 * function that allocates stack dynamically, so it is never allocated
 * either.  r11 and r12 are the spill scratch registers of the general
 * class, f0 and f31 those of the floating class (f31 belongs to the caller,
 * so a function that spills saves it).
 *
 * The lowering of one function keeps its own state after the state the shared
 * core reads (struct p64_state): the functions of this file that take a
 * struct ppc_isel are only called with the one p64_lower_function makes.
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
 * The offset from the stack pointer of the parameter save area a call reserves, and of the word where r2 is saved.
 */
#define P64_PSA_BASE			32
#define P64_TOC_SAVE_OFFSET		24

/*
 * The least a call that has arguments reserves for its parameter save area, in bytes.
 */
#define P64_MIN_CALL_AREA		64U

/*
 * Where the size of the parameter save area sits in the packed operand of a call.
 */
#define P64_PACK_PSA_SHIFT		8

/*
 * The largest block copied inline, in bytes.
 */
#define P64_INLINE_COPY_LIMIT		32U

/*
 * The range of a signed 16-bit displacement.
 */
#define P64_DISP_MIN			(-32768)
#define P64_DISP_MAX			32767

/*
 * The bytes at the bottom of every frame that has one: the back chain, the
 * condition register save, the link register save and the TOC save of the
 * frame the callee builds below.
 */
#define P64_HEADER_BYTES		32

/*
 * Where a function that calls another saves the link register: in the
 * header of its caller's frame.
 */
#define P64_LR_SAVE_OFFSET		16

/*
 * The most callee-saved registers a function saves: r14 to r31 and f14 to f31.
 */
#define P64_SAVED_LIMIT			36U

/*
 * The largest frame the prologue builds with one store-with-update: a
 * multiple of 16 that the signed 16-bit displacement reaches.  A larger frame
 * is made with the size in a register.
 */
#define P64_FRAME_SMALL			32752U

/*
 * The largest frame size and displacement the frame layout supports: the
 * size is built from a high and a low half of 16 bits, and a displacement
 * from a high half added to the base and a low half.
 */
#define P64_FRAME_LIMIT			0x70000000UL

/*
 * A place in memory: a register or a frame slot, and a displacement from it.
 */
struct p64_place {
	cg_reg base;			/* the base register, or CG_REG_NONE when the place is in a slot */
	int32_t slot;			/* the frame slot, or -1 when the place is at a register */
	int64_t disp;
};

/*
 * The state of lowering one function: what the shared core reads comes first,
 * so that a pointer to this is a pointer to a struct ppc_isel.
 */
struct p64_state {
	struct ppc_isel base;
	int32_t entry_args_slot;		/* the slot of size zero that stands for the caller's parameter save area, or -1 */
	int32_t temp_slot;			/* eight bytes a value passes through between a general and a floating register, or -1 */
	unsigned first_variable_doubleword;	/* variadic function: the doubleword of the parameter save area where the unnamed arguments start */
	const struct ir_inst *current_inst;	/* the instruction being lowered, for diagnostics */
};

/*
 * What the frame layout of one function works out before it changes anything:
 * the registers it saves, how much it holds below and above the slots, and
 * how its slots are addressed.
 */
struct p64_frame {
	cg_reg saved[P64_SAVED_LIMIT];		/* the callee-saved registers to save, general ones first, each in register order */
	unsigned saved_count;
	int has_calls;				/* the function calls another, so it saves the link register */
	int uses_frame_pointer;			/* r1 moves (dynamic allocation), so slots are addressed from r31 */
	uint64_t outgoing;			/* the bytes at the bottom: the header and the largest parameter save area of a call */
	uint64_t size;				/* the bytes the prologue takes from r1, a multiple of 16, or 0 when there is no frame */
	cg_reg base;				/* the register the slots are addressed from */
};

/*
 * The general registers allocation may use, in preference order:
 * the caller-saved argument registers first so that a leaf function saves nothing, then the callee-saved ones.
 */
static const cg_reg p64_gpr_allocatable[] = {
	PPC_R3, PPC_R4, PPC_R5, PPC_R6, PPC_R7, PPC_R8, PPC_R9, PPC_R10,
	PPC_R14, PPC_R15, PPC_R16, PPC_R17, PPC_R18, PPC_R19, PPC_R20, PPC_R21,
	PPC_R22, PPC_R23, PPC_R24, PPC_R25, PPC_R26, PPC_R27, PPC_R28, PPC_R29,
	PPC_R30,
	CG_REG_NONE
};

/*
 * The two general registers reserved for spill reloads: the scratch registers of the calling convention.
 */
static const cg_reg p64_gpr_scratch[] = {
	PPC_R11, PPC_R12, CG_REG_NONE
};

/*
 * The floating-point registers allocation may use.
 * f13 carries the thirteenth floating argument, so it is allocated and not a scratch register.
 * f31 is a scratch register of spill reloads; every other register from f1 to f30 is allocated.
 */
static const cg_reg p64_fpr_allocatable[] = {
	PPC_F1, PPC_F2, PPC_F3, PPC_F4, PPC_F5, PPC_F6, PPC_F7, PPC_F8,
	PPC_F9, PPC_F10, PPC_F11, PPC_F12, PPC_F13, PPC_F14, PPC_F15, PPC_F16,
	PPC_F17, PPC_F18, PPC_F19, PPC_F20, PPC_F21, PPC_F22, PPC_F23, PPC_F24,
	PPC_F25, PPC_F26, PPC_F27, PPC_F28, PPC_F29, PPC_F30,
	CG_REG_NONE
};

/*
 * The two floating-point registers reserved for spill reloads.
 */
static const cg_reg p64_fpr_scratch[] = {
	PPC_F0, PPC_F31, CG_REG_NONE
};

/*
 * The register classes of the 64-bit PowerPC.
 *
 * Values referenced: [ELFV2] 2.2.1.1 Table 2.19 (r14 to r31 and f14 to f31 belong to the caller;
 * r0, r11, r12 and f0 are volatile scratch registers; f1 to f13 carry arguments).
 */
static const struct cg_reg_class p64_classes[2] = {
	{ "gpr", 8, p64_gpr_allocatable, p64_gpr_scratch, PPC_GPR_CALLEE_SAVED },
	{ "fpr", 8, p64_fpr_allocatable, p64_fpr_scratch, PPC_FPR_CALLEE_SAVED }
};

static struct p64_state *p64_state(struct ppc_isel *isel);
static struct cg_inst *p64_append(struct ppc_isel *isel, uint32_t opcode, unsigned operand_count);
static void p64_emit1(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first);
static void p64_emit2(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
static void p64_emit3(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third);
static void p64_emit4(struct ppc_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third, struct cg_operand fourth);
static struct cg_operand p64_reg(cg_reg reg, unsigned size);
static struct cg_operand p64_imm(int64_t value);
static cg_reg p64_new_gpr(struct ppc_isel *isel);
static cg_reg p64_new_fpr(struct ppc_isel *isel);
static uint32_t p64_ir_block(const struct ppc_isel *isel, uint32_t block);
static int64_t p64_sext(uint64_t value, unsigned bits);
static uint64_t p64_zext(uint64_t value, unsigned bits);
static void p64_error(struct ppc_isel *isel, const char *message);
static int32_t p64_entry_args_slot(struct ppc_isel *isel);
static int32_t p64_temp_slot(struct ppc_isel *isel);
static void p64_note_use(unsigned *use_count, const struct ir_operand *operand);
static void p64_count_uses(struct ppc_isel *isel);
static void p64_map_registers(struct ppc_isel *isel);
static void p64_lower_block(struct ppc_isel *isel, const struct ir_block *block);
static void p64_lower_inst(struct ppc_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static void p64_symbol_address(struct ppc_isel *isel, cg_reg dest, uint32_t symbol, int64_t offset);
static int p64_symbol_is_bound_here(const struct ir_module *module, uint32_t symbol);
static void p64_lower_tls_address(struct ppc_isel *isel, cg_reg dest, uint32_t symbol, int64_t offset);
static void p64_add_immediate(struct ppc_isel *isel, cg_reg dest, cg_reg base, int64_t value);
static cg_reg p64_value(struct ppc_isel *isel, const struct ir_operand *operand, enum ir_type type);
static cg_reg p64_extended_value(struct ppc_isel *isel, const struct ir_operand *operand, enum ir_type type, enum ir_ext ext);
static struct p64_place p64_place_of_register(cg_reg base, int64_t disp);
static struct p64_place p64_place_of_slot(int32_t slot, int64_t disp);
static struct p64_place p64_place_of_operand(struct ppc_isel *isel, const struct ir_operand *operand, int64_t offset);
static struct cg_operand p64_memory(struct ppc_isel *isel, const struct p64_place *place, int64_t delta, unsigned size);
static cg_reg p64_address_of_place(struct ppc_isel *isel, const struct p64_place *place, int64_t delta);
static void p64_runtime_call(struct ppc_isel *isel, const char *name, cg_reg first, cg_reg second, uint64_t size);
static unsigned p64_piece_size(uint64_t remaining, unsigned align);
static void p64_copy(struct ppc_isel *isel, const struct p64_place *dest, const struct p64_place *source, uint64_t size, unsigned align);
static void p64_load_part(struct ppc_isel *isel, cg_reg dest, const struct p64_place *place, uint64_t value_offset, unsigned size, int left);
static void p64_store_part(struct ppc_isel *isel, const struct p64_place *place, uint64_t value_offset, unsigned size, cg_reg source, int left);
static void p64_load_fpr(struct ppc_isel *isel, cg_reg dest, const struct p64_place *place, uint64_t value_offset, unsigned size, unsigned align);
static void p64_store_fpr(struct ppc_isel *isel, const struct p64_place *place, uint64_t value_offset, unsigned size, cg_reg source, unsigned align);
static void p64_fpr_to_gpr(struct ppc_isel *isel, cg_reg dest, cg_reg source, unsigned size);
static void p64_gpr_to_fpr(struct ppc_isel *isel, cg_reg dest, cg_reg source, unsigned size);
static int p64_part_is_left(const struct ir_agg *agg, const struct p64_part *part);
static void p64_tail_of(const struct ir_agg *agg, const struct p64_arg_loc *loc, uint64_t *value_offset, uint64_t *size, int64_t *dest_adjust, unsigned *align);
static void p64_send_parts(struct ppc_isel *isel, const struct p64_arg_loc *loc, const struct ir_agg *agg, const struct p64_place *source, unsigned *gpr_mask);
static void p64_send_tail(struct ppc_isel *isel, const struct p64_arg_loc *loc, const struct ir_agg *agg, const struct p64_place *source);
static void p64_send_stack_scalar(struct ppc_isel *isel, const struct ir_call_arg *arg, const struct p64_arg_loc *loc);
static void p64_send_register_scalar(struct ppc_isel *isel, const struct ir_call_arg *arg, const struct p64_arg_loc *loc, unsigned *gpr_mask);
static void p64_take_result(struct ppc_isel *isel, const struct ir_inst *inst, const struct p64_arg_loc *ret);
static void p64_receive_parts(struct ppc_isel *isel, const struct p64_arg_loc *loc, const struct ir_agg *agg, const struct p64_place *dest);
static void p64_receive_tail(struct ppc_isel *isel, const struct p64_arg_loc *loc, const struct ir_agg *agg, const struct p64_place *dest);
static void p64_receive_scalar(struct ppc_isel *isel, const struct ir_param *param, const struct p64_arg_loc *loc);
static void p64_lower_return(struct ppc_isel *isel, const struct ir_inst *inst);
static void p64_lower_copy_float(struct ppc_isel *isel, const struct ir_inst *inst);
static void p64_lower_constant_float(struct ppc_isel *isel, const struct ir_inst *inst);
static void p64_lower_alloca(struct ppc_isel *isel, const struct ir_inst *inst);
static void p64_lower_stacksave(struct ppc_isel *isel, const struct ir_inst *inst);
static void p64_lower_stackrestore(struct ppc_isel *isel, const struct ir_inst *inst);
static void p64_lower_vastart(struct ppc_isel *isel, const struct ir_inst *inst);
static void p64_lower_vaarg(struct ppc_isel *isel, const struct ir_inst *inst);
static void p64_lower_vacopy(struct ppc_isel *isel, const struct ir_inst *inst);
static void p64_frame_scan(const struct cg_func *func, struct p64_frame *frame, uint64_t *area_need, int *has_slots);
static void p64_frame_note_register(uint64_t *named, cg_reg reg);
static void p64_frame_fix_displacements(struct cg_func *func);
static uint32_t p64_frame_put(struct cg_block *block, uint32_t position, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third);
static uint32_t p64_frame_put_save(struct cg_block *block, uint32_t position, cg_reg reg, cg_reg base, int64_t disp, int is_load);
static void p64_frame_insert_prologue(struct cg_func *func, const struct p64_frame *frame);
static uint32_t p64_frame_insert_epilogue(struct cg_block *block, uint32_t position, const struct p64_frame *frame);
static int64_t p64_displacement_high(int64_t displacement);
static int p64_displacement_fits(int64_t displacement);

/*
 * The code generator of the 64-bit PowerPC.
 */
const struct cg_target_ops p64_cg_target_ops = {
	&zc_target_ppc64,
	2,
	p64_classes,
	p64_lower_function,
	ppc_operand_info,
	ppc_successors,
	p64_spill_code,
	p64_finish_frame,
	ppc_emit_body,
	ppc_register_name,
	NULL,
	NULL
};

/*
 * Lowers one IR function into MIR with virtual registers: the calling convention, then each instruction.
 *
 * Block 0 holds the copies of the parameters out of the registers and the
 * parameter save area and jumps to block 1; IR block n is block n + 1.
 * Returns 0, or -1 after a diagnostic.
 */
int
p64_lower_function(
	struct cg_func *out,
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
{
	struct p64_state state;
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
	isel->variant.word = 8;
	isel->variant.target = &zc_target_ppc64;
	isel->hidden_return = CG_REG_NONE;
	isel->symbol_address = p64_symbol_address;
	state.entry_args_slot = -1;
	state.temp_slot = -1;
	errors_before = diag->error_count;

	/* Counts the uses of each register, then gives every register and slot its machine form. */
	p64_count_uses(isel);
	p64_map_registers(isel);

	/* Creates the entry block and then one block for each IR block, so that IR block n is block n + 1. */
	cg_block_new(out);
	isel->block_base = 1;
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		cg_block_new(out);

	/* Copies the parameters out of the places the calling convention put them and goes to the first block. */
	isel->current = 0;
	p64_isel_entry(isel);
	p64_emit1(isel, PPC_B, cg_opd_block(isel->block_base));

	/* A function that makes a dynamic allocation addresses its frame from a fixed register. */
	if (func->calls_alloca)
		out->needs_frame_pointer = 1;

	/* Lowers each IR block into its machine block. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		p64_lower_block(isel, ir_block_at(func, block_number));

	/* Reports a function that had a form this lowering cannot do. */
	if (diag->error_count != errors_before)
		return -1;

	/* Succeeded: the function is in machine form with virtual registers. */
	return 0;
}

/*
 * Lowers the entry of a function: the parameters.
 *
 * The global entry and the local entry are the same text in every function
 * and are written by the text output, not here.  A hidden result pointer is
 * kept in a register for the return, a variadic function saves its argument
 * registers in the parameter save area, and each parameter is copied out of
 * its register, or its place in the area, into its register or its slot.
 */
void
p64_isel_entry(
	struct ppc_isel *isel)
{
	const struct ir_func *func;
	const struct ir_param *param;
	const struct p64_arg_loc *loc;
	struct p64_state *state;
	struct p64_place place;
	enum ir_type *types;
	const struct ir_agg **aggs;
	unsigned count;
	unsigned number;

	state = p64_state(isel);
	func = isel->func;
	count = (unsigned)func->params.count;

	/* Lays out the parameters as a caller would have placed them. */
	types = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(enum ir_type), sizeof(enum ir_type));
	aggs = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(const struct ir_agg *), sizeof(const struct ir_agg *));
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		types[number] = param->type;
		aggs[number] = param->agg;
	}

	p64_layout_call(count, types, (const struct ir_agg *const *)aggs, count, 0, func->ret_type, func->ret_agg, isel->arena, &isel->params.p64);

	/* The address a result in memory goes to arrives in r3; keep it for the return. */
	if (isel->params.p64.ret.by_hidden_pointer) {
		isel->hidden_return = p64_new_gpr(isel);
		p64_emit2(isel, PPC_MR, p64_reg(isel->hidden_return, 8), p64_reg(PPC_R3, 8));
	}

	/* A variadic function writes the eight argument registers into the homes of the parameter save area, where va_arg finds the unnamed arguments. */
	if (func->variadic) {
		for (number = 0;
		     number < 8;
		     number++) {
			place = p64_place_of_slot(p64_entry_args_slot(isel), (int64_t)number * 8);
			p64_emit2(isel, PPC_STORE, p64_memory(isel, &place, 0, 8), p64_reg(PPC_R3 + number, 8));
		}

		/* The first unnamed argument is the doubleword after the ones the named parameters cover. */
		if (isel->params.p64.psa_bytes <= 64)
			state->first_variable_doubleword = isel->params.p64.gpr_used;
		else
			state->first_variable_doubleword = (unsigned)(isel->params.p64.psa_bytes / 8);
	}

	/* Copies each parameter that arrives in registers. */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		loc = &isel->params.p64.args[number];
		if (param->type != IR_BLK) {
			p64_receive_scalar(isel, param, loc);
			continue;
		}

		/* An aggregate is rebuilt in its slot from the register parts. */
		place = p64_place_of_slot(isel->slot_map[param->slot], 0);
		p64_receive_parts(isel, loc, param->agg, &place);
	}

	/* The tails of the aggregates in the save area come last: copying a large one may call memcpy, which destroys the argument registers the parameters after it are still to be read from. */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		if (param->type != IR_BLK)
			continue;

		loc = &isel->params.p64.args[number];
		place = p64_place_of_slot(isel->slot_map[param->slot], 0);
		p64_receive_tail(isel, loc, param->agg, &place);
	}
}

/*
 * Lowers a call: the arguments, then the branch and the result.
 *
 * What the layout puts in the parameter save area is written first, since
 * copying a large aggregate may call memcpy and destroy the argument
 * registers.  The registers follow; a general register of a doubleword that
 * a floating register took gets a zero, so that the call reads only
 * registers that something has written.  A direct call is a branch to the
 * symbol followed by the word the linker may rewrite; an indirect call saves
 * r2, takes the target in r12 and the count register and restores r2.
 */
void
p64_isel_call(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_call *call;
	struct p64_call_layout layout;
	struct cg_inst *branch;
	struct p64_place place;
	enum ir_type *types;
	const struct ir_agg **aggs;
	cg_reg target;
	cg_reg address;
	unsigned gpr_mask;
	unsigned count;
	unsigned number;
	unsigned packed;

	call = inst->call;
	count = call->arg_count;

	/* Lays out the arguments and the result. */
	types = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(enum ir_type), sizeof(enum ir_type));
	aggs = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(const struct ir_agg *), sizeof(const struct ir_agg *));
	for (number = 0;
	     number < count;
	     number++) {
		types[number] = call->args[number].type;
		aggs[number] = call->args[number].agg;
	}

	p64_layout_call(count, types, (const struct ir_agg *const *)aggs, call->fixed_count, call->unprototyped, call->ret_type, call->ret_agg, isel->arena, &layout);

	/* The parts of the arguments in the save area are stored first. */
	for (number = 0;
	     number < count;
	     number++) {
		if (!layout.args[number].in_psa)
			continue;

		if (call->args[number].type == IR_BLK) {
			place = p64_place_of_operand(isel, &call->args[number].value, 0);
			p64_send_tail(isel, &layout.args[number], call->args[number].agg, &place);
		} else {
			p64_send_stack_scalar(isel, &call->args[number], &layout.args[number]);
		}
	}

	/* An aggregate result in memory is passed as a hidden first argument. */
	gpr_mask = 0;
	if (layout.ret.by_hidden_pointer) {
		address = p64_value(isel, &call->ret_address, IR_I64);
		p64_emit2(isel, PPC_MR, p64_reg(PPC_R3, 8), p64_reg(address, 8));
		gpr_mask |= 1U;
	}

	/* The arguments that travel in registers. */
	for (number = 0;
	     number < count;
	     number++) {
		if (layout.args[number].part_count == 0)
			continue;

		if (call->args[number].type == IR_BLK) {
			place = p64_place_of_operand(isel, &call->args[number].value, 0);
			p64_send_parts(isel, &layout.args[number], call->args[number].agg, &place, &gpr_mask);
		} else {
			p64_send_register_scalar(isel, &call->args[number], &layout.args[number], &gpr_mask);
		}
	}

	/* A general register the call reads but nothing wrote (its doubleword went to a floating register) is zeroed. */
	for (number = 0;
	     number < layout.gpr_used;
	     number++) {
		if ((gpr_mask & (1U << number)) == 0)
			p64_emit2(isel, PPC_LI, p64_reg(PPC_R3 + number, 8), p64_imm(0));
	}

	/* The save area is part of the frame of the caller. */
	if (layout.psa_bytes > isel->max_call_stack)
		isel->max_call_stack = layout.psa_bytes;

	packed = layout.gpr_used | (layout.fpr_used << 4) | (unsigned)(layout.psa_bytes << P64_PACK_PSA_SHIFT);
	isel->out->has_calls = 1;

	/* A direct call is a branch to the symbol and a word after it. */
	if (call->callee.kind == IR_OPD_GLOBAL) {
		branch = p64_append(isel, PPC_BL, 2);
		branch->op[0] = cg_opd_sym(call->callee.u.global.symbol + 1, call->callee.u.global.offset, CG_REF_CALL);
		branch->op[1] = p64_imm((int64_t)packed);
		p64_append(isel, PPC_NOP_AFTER_CALL, 0);
	} else {
		/* An indirect call: r2 is saved where the callee's linkage code expects it, the target goes to r12 and the count register. */
		target = p64_value(isel, &call->callee, IR_I64);
		place = p64_place_of_register(PPC_R1, P64_TOC_SAVE_OFFSET);
		p64_emit2(isel, PPC_STORE, p64_memory(isel, &place, 0, 8), p64_reg(PPC_R2, 8));
		p64_emit2(isel, PPC_MR, p64_reg(PPC_R12, 8), p64_reg(target, 8));
		p64_emit1(isel, PPC_MTCTR, p64_reg(PPC_R12, 8));
		p64_emit1(isel, PPC_BCTRL, p64_imm((int64_t)packed));
		p64_append(isel, PPC_TOC_RESTORE, 0);
	}

	/* The result. */
	p64_take_result(isel, inst, &layout.ret);
}

/*
 * Lowers the address of a global symbol relative to the TOC pointer.
 */
void
p64_isel_address(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;

	/* The result register takes the address of the symbol and its offset. */
	result = isel->vreg_map[inst->result];
	p64_symbol_address(isel, result, inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
}

/*
 * Appends the load or store of a physical register from or to a spill slot.
 *
 * A floating-point register is spilled as a double, whatever the value in it
 * was made from, so a single survives unchanged.
 */
void
p64_spill_code(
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

	ZC_UNUSED_PARAMETER(func);

	/* The two classes differ only in the instruction that moves the register. */
	load_opcode = PPC_LOAD;
	store_opcode = PPC_STORE;
	if (reg_class == PPC_CLASS_FPR) {
		load_opcode = PPC_LFD;
		store_opcode = PPC_STFD;
	}

	/* A load reads the slot into the register; a store writes the register to the slot. */
	inst = zc_vec_push(insts);
	memset(inst, 0, sizeof(*inst));
	inst->operand_count = 2;
	if (is_load) {
		inst->opcode = load_opcode;
		inst->op[0] = cg_opd_reg(reg, 8);
		inst->op[1] = cg_opd_slot((uint32_t)slot, 0, 8);
	} else {
		inst->opcode = store_opcode;
		inst->op[0] = cg_opd_slot((uint32_t)slot, 0, 8);
		inst->op[1] = cg_opd_reg(reg, 8);
	}
}

/*
 * Lays out the frame of an allocated function: slots, saves, prologue and epilogues.
 *
 * From the stack pointer upward: the header and the largest parameter save
 * area of a call (the outgoing area), the callee-saved registers the function
 * uses, then the slots.  The frame is a multiple of 16 bytes.  Above it, in the
 * caller's frame, are the link register save word and the parameter save
 * area the caller gave this function, which the slot of size zero stands for.
 *
 * A function that calls nothing, saves nothing and has no slot has no frame.
 * A function that moves r1 for a dynamic allocation addresses its slots from
 * r31, set to r1 after the prologue, and gives the frame back by adding its
 * size to r31 (the back chain of the old frame may have been overwritten by the
 * allocation).  A frame too large for one store-with-update is made with the
 * size in a register.
 *
 * Values referenced: [ELFV2] 2.2.2 "The Stack Frame" (the back chain at the stack pointer,
 * the link register save word at 16 of the caller's frame, the parameter save
 * area at 32 of the caller's frame, a frame size that is a multiple of 16) and 2.3.3.1
 * "Prologue and Epilogue".
 */
void
p64_finish_frame(
	struct cg_func *func)
{
	struct p64_frame frame;
	struct cg_block *block;
	struct cg_inst *inst;
	struct cg_slot *slot;
	uint64_t area_need;
	uint64_t slots_end;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t slot_number;
	unsigned max_align;
	int has_slots;
	int frame_needed;

	/* Finds the registers to save and what the calls and the slots need. */
	memset(&frame, 0, sizeof(frame));
	p64_frame_scan(func, &frame, &area_need, &has_slots);

	/* A function with nothing to keep in memory and no call needs no frame. */
	frame_needed = 0;
	if (frame.has_calls || frame.saved_count != 0 || has_slots || frame.uses_frame_pointer)
		frame_needed = 1;

	/* Sizes the frame: the outgoing area, then the saves, then the slots, rounded up to 16 bytes. */
	frame.base = PPC_R1;
	if (frame.uses_frame_pointer)
		frame.base = PPC_R31;

	frame.outgoing = 0;
	frame.size = 0;
	if (frame_needed) {
		frame.outgoing = cg_align_up(P64_HEADER_BYTES + area_need, 16);
		slots_end = cg_frame_assign(func, frame.outgoing + (uint64_t)frame.saved_count * 8, &max_align);
		if (max_align > 16)
			zc_internal_error(__FILE__, __LINE__, "slot aligned more than the stack");

		frame.size = cg_align_up(slots_end, 16);
		if (frame.size > P64_FRAME_LIMIT)
			zc_internal_error(__FILE__, __LINE__, "frame too large");
	}

	/* The slot of size zero stands for the start of the parameter save area the caller made, above the frame and the header. */
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		slot = cg_slot_at(func, slot_number);
		if (slot->size == 0)
			slot->offset = (int64_t)(frame.size + P64_HEADER_BYTES);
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
				inst_number = p64_frame_insert_epilogue(block, inst_number, &frame);

			inst_number++;
		}
	}

	p64_frame_insert_prologue(func, &frame);

	/* Rewrites the accesses whose displacement an instruction cannot hold, the prologue and the epilogues included. */
	p64_frame_fix_displacements(func);

	/* The stack goes down by the whole frame, the saves in it. */
	func->frame_size = frame.size;
}

/* Returns the state of the 64-bit lowering that holds this isel. */
static struct p64_state *
p64_state(
	struct ppc_isel *isel)
{
	/* The shared state is the first member of the state of this file. */
	return (struct p64_state *)isel;
}

/* Appends an empty instruction to the block being lowered. */
static struct cg_inst *
p64_append(
	struct ppc_isel *isel,
	uint32_t opcode,
	unsigned operand_count)
{
	struct cg_block *block;
	struct cg_inst *inst;
	struct p64_state *state;

	/* Finds the machine block and adds the instruction to it. */
	block = cg_block_at(isel->out, isel->current);
	state = p64_state(isel);
	inst = cg_append(block, opcode, operand_count, NULL);
	if (state->current_inst != NULL)
		inst->loc = state->current_inst->loc;

	/* Succeeded: the instruction, whose operands the caller fills. */
	return inst;
}

/* Appends an instruction of one operand. */
static void
p64_emit1(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operand. */
	inst = p64_append(isel, opcode, 1);
	inst->op[0] = first;
}

/* Appends an instruction of two operands. */
static void
p64_emit2(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = p64_append(isel, opcode, 2);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Appends an instruction of three operands. */
static void
p64_emit3(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = p64_append(isel, opcode, 3);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Appends an instruction of four operands. */
static void
p64_emit4(
	struct ppc_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third,
	struct cg_operand fourth)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = p64_append(isel, opcode, 4);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
	inst->op[3] = fourth;
}

/* Returns a register operand of size bytes. */
static struct cg_operand
p64_reg(
	cg_reg reg,
	unsigned size)
{
	struct cg_operand operand;

	operand = cg_opd_reg(reg, size);

	/* Succeeded: the operand. */
	return operand;
}

/* Returns an immediate operand. */
static struct cg_operand
p64_imm(
	int64_t value)
{
	struct cg_operand operand;

	operand = cg_opd_imm(value, 8);

	/* Succeeded: the operand. */
	return operand;
}

/* Returns a new virtual register of the general class. */
static cg_reg
p64_new_gpr(
	struct ppc_isel *isel)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, PPC_CLASS_GPR);

	/* Succeeded: the new register. */
	return reg;
}

/* Returns a new virtual register of the floating-point class. */
static cg_reg
p64_new_fpr(
	struct ppc_isel *isel)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, PPC_CLASS_FPR);

	/* Succeeded: the new register. */
	return reg;
}

/* Returns the machine block of an IR block. */
static uint32_t
p64_ir_block(
	const struct ppc_isel *isel,
	uint32_t block)
{
	/* The entry block comes first, so every IR block moves up by the base. */
	return block + isel->block_base;
}

/* Returns the low bits of a value as a signed number. */
static int64_t
p64_sext(
	uint64_t value,
	unsigned bits)
{
	uint64_t sign;
	uint64_t low;

	/* A full-width value is its own signed form. */
	if (bits >= 64)
		return (int64_t)value;

	/* Takes the low bits and subtracts twice the sign bit when it is set. */
	sign = (uint64_t)1 << (bits - 1);
	low = value & (((uint64_t)1 << bits) - 1);
	if ((low & sign) != 0)
		return (int64_t)low - (int64_t)((uint64_t)1 << bits);

	/* Succeeded: a non-negative value. */
	return (int64_t)low;
}

/* Returns the low bits of a value as an unsigned number. */
static uint64_t
p64_zext(
	uint64_t value,
	unsigned bits)
{
	/* A full-width value is its own unsigned form. */
	if (bits >= 64)
		return value;

	/* Succeeded: the bits below the width. */
	return value & (((uint64_t)1 << bits) - 1);
}

/* Reports a form this lowering cannot do, at the instruction being lowered. */
static void
p64_error(
	struct ppc_isel *isel,
	const char *message)
{
	struct p64_state *state;
	const struct zc_loc *loc;

	/* The location of the instruction, when there is one. */
	state = p64_state(isel);
	loc = NULL;
	if (state->current_inst != NULL)
		loc = &state->current_inst->loc;

	zc_error(isel->diag, loc, "%s", message);
}

/* Returns the machine slot that stands for the start of the caller's parameter save area, making it the first time it is needed. */
static int32_t
p64_entry_args_slot(
	struct ppc_isel *isel)
{
	struct p64_state *state;

	/* The slot has no size; the frame layout puts it where the caller's parameter save area begins. */
	state = p64_state(isel);
	if (state->entry_args_slot < 0)
		state->entry_args_slot = (int32_t)cg_slot_new(isel->out, 0, 16);

	/* Succeeded: the slot of the parameter save area. */
	return state->entry_args_slot;
}

/* Returns the machine slot a value passes through between a general and a floating register, making it the first time it is needed. */
static int32_t
p64_temp_slot(
	struct ppc_isel *isel)
{
	struct p64_state *state;

	/* One doubleword is enough for a double. */
	state = p64_state(isel);
	if (state->temp_slot < 0)
		state->temp_slot = (int32_t)cg_slot_new(isel->out, 8, 8);

	/* Succeeded: the slot. */
	return state->temp_slot;
}

/* Adds one operand's register to the use counts. */
static void
p64_note_use(
	unsigned *use_count,
	const struct ir_operand *operand)
{
	/* Only a register operand is a use of a register. */
	if (operand->kind == IR_OPD_VREG)
		use_count[operand->u.vreg]++;
}

/* Counts the uses of every IR register of the function and finds the slot addresses that fold into the one memory access that reads them. */
static void
p64_count_uses(
	struct ppc_isel *isel)
{
	const struct ir_param *param;
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *inst;
	unsigned *definition_count;
	const struct ir_inst **definition;
	const struct ir_inst **folded;
	uint32_t *definition_block;
	size_t register_total;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned number;
	unsigned operand_number;
	ir_vreg address;

	func = isel->func;
	register_total = (size_t)func->vreg_count + 1;

	/* Makes the tables indexed by IR register. */
	isel->use_count = zc_arena_alloc(isel->arena, register_total * sizeof(unsigned), sizeof(unsigned));
	folded = zc_arena_alloc(isel->arena, register_total * sizeof(const struct ir_inst *), sizeof(const struct ir_inst *));
	definition_count = zc_arena_alloc(isel->arena, register_total * sizeof(unsigned), sizeof(unsigned));
	definition = zc_arena_alloc(isel->arena, register_total * sizeof(const struct ir_inst *), sizeof(const struct ir_inst *));
	definition_block = zc_arena_alloc(isel->arena, register_total * sizeof(uint32_t), sizeof(uint32_t));
	memset(isel->use_count, 0, register_total * sizeof(unsigned));
	memset((void *)folded, 0, register_total * sizeof(const struct ir_inst *));
	memset(definition_count, 0, register_total * sizeof(unsigned));
	memset((void *)definition, 0, register_total * sizeof(const struct ir_inst *));
	memset(definition_block, 0, register_total * sizeof(uint32_t));
	isel->folded_address = folded;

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
				p64_note_use(isel->use_count, &inst->a[operand_number]);

			/* A call also reads its callee, its arguments and the address its result goes to. */
			if (inst->op == IR_CALL) {
				p64_note_use(isel->use_count, &inst->call->callee);
				p64_note_use(isel->use_count, &inst->call->ret_address);
				for (number = 0;
				     number < inst->call->arg_count;
				     number++)
					p64_note_use(isel->use_count, &inst->call->args[number].value);
			}

			/* Remembers where the register is defined. */
			if (inst->result != 0) {
				definition_count[inst->result]++;
				definition[inst->result] = inst;
				definition_block[inst->result] = block_number;
			}
		}
	}

	/* A slot address defined once, in the block that reads it once as the address of a load, a store, a copy or a fill, needs no register of its own. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op != IR_LOAD && inst->op != IR_STORE && inst->op != IR_MEMCPY && inst->op != IR_MEMSET)
				continue;

			if (inst->a[0].kind != IR_OPD_VREG)
				continue;

			address = inst->a[0].u.vreg;
			if (definition[address] == NULL)
				continue;

			if (definition[address]->op != IR_SLOTADDR)
				continue;

			if (definition_count[address] != 1 || isel->use_count[address] != 1)
				continue;

			if (definition_block[address] != block_number)
				continue;

			folded[address] = definition[address];
		}
	}
}

/* Gives every IR register a virtual register of its class and every IR slot a machine slot. */
static void
p64_map_registers(
	struct ppc_isel *isel)
{
	const struct ir_func *func;
	const struct ir_slot *ir_slot;
	enum ir_type type;
	size_t register_total;
	uint32_t slot_count;
	uint32_t slot_number;
	uint32_t register_number;

	func = isel->func;
	register_total = (size_t)func->vreg_count + 1;
	slot_count = (uint32_t)func->slots.count;

	/* Makes the maps. */
	isel->vreg_map = zc_arena_alloc(isel->arena, register_total * sizeof(cg_reg), sizeof(cg_reg));
	isel->slot_map = zc_arena_alloc(isel->arena, ((size_t)slot_count + 1) * sizeof(int32_t), sizeof(int32_t));
	memset(isel->vreg_map, 0, register_total * sizeof(cg_reg));

	/* Creates the frame slots first and in order, so that IR slot n is machine slot n. */
	for (slot_number = 0;
	     slot_number < slot_count;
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

		switch (type) {
		case IR_I8:
		case IR_I16:
		case IR_I32:
		case IR_I64:
			isel->vreg_map[register_number] = cg_vreg_new(isel->out, PPC_CLASS_GPR);
			break;

		case IR_F32:
		case IR_F64:
			isel->vreg_map[register_number] = cg_vreg_new(isel->out, PPC_CLASS_FPR);
			break;

		case IR_VOID:
		case IR_BLK:
			/* No register ever holds these. */
			break;

		default:
			zc_error(isel->diag, NULL, "%s: the 64-bit PowerPC has no register for a %s value", isel->out->name, ir_type_name(type));
			break;
		}
	}
}

/* Lowers one IR block. */
static void
p64_lower_block(
	struct ppc_isel *isel,
	const struct ir_block *block)
{
	const struct ir_inst *inst;
	const struct ir_inst *next;
	uint32_t inst_count;
	uint32_t inst_number;

	/* The instructions of this block go to its machine block. */
	isel->current = p64_ir_block(isel, block->index);
	inst_count = ir_inst_count(block);

	/* Lowers the instructions in order. */
	for (inst_number = 0;
	     inst_number < inst_count;
	     inst_number++) {
		inst = ir_inst_at(block, inst_number);
		next = NULL;
		if (inst_number + 1 < inst_count)
			next = ir_inst_at(block, inst_number + 1);

		p64_lower_inst(isel, inst, next);
	}
}

/* Lowers one IR instruction, by the part of the selection that owns it. */
static void
p64_lower_inst(
	struct ppc_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	struct p64_state *state;
	cg_reg result;

	state = p64_state(isel);
	state->current_inst = inst;

	/* The extended floating types have no register on this CPU: long double is a double. */
	if (inst->type == IR_F80 || inst->type == IR_F128 || inst->from_type == IR_F80 || inst->from_type == IR_F128) {
		p64_error(isel, "the 64-bit PowerPC has no extended floating type");
		state->current_inst = NULL;
		return;
	}

	/* Lowers the instruction by its operation. */
	switch (inst->op) {
	case IR_COPY:
		if (ir_type_is_float(inst->type))
			p64_lower_copy_float(isel, inst);
		else
			ppc_isel_word_op(isel, inst);
		break;

	case IR_CONST:
		if (ir_type_is_float(inst->type))
			p64_lower_constant_float(isel, inst);
		else
			ppc_isel_word_op(isel, inst);
		break;

	case IR_SLOTADDR:
		/* A slot address that is folded into its one access needs no instruction. */
		if (isel->folded_address[inst->result] == inst)
			break;

		result = isel->vreg_map[inst->result];
		p64_emit2(isel, PPC_ADDI, p64_reg(result, 8), cg_opd_slot((uint32_t)isel->slot_map[inst->slot], 0, 8));
		break;

	case IR_GLOBALADDR:
		p64_isel_address(isel, inst);
		break;

	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
	case IR_NEG:
	case IR_NOT:
	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
		ppc_isel_word_op(isel, inst);
		break;

	case IR_ICMP:
		/* A comparison that the branch right after it reads, and nothing else does, is fused with the branch. */
		isel->fused_compare = NULL;
		if (next != NULL && next->op == IR_CBR && next->a[0].kind == IR_OPD_VREG &&
		    next->a[0].u.vreg == inst->result && isel->use_count[inst->result] == 1)
			isel->fused_compare = inst;

		ppc_isel_word_op(isel, inst);
		break;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_FNEG:
	case IR_FPEXT:
	case IR_FPTRUNC:
		ppc_isel_fp_op(isel, inst);
		break;

	case IR_FCMP:
		/* A comparison that the branch right after it reads, and nothing else does, is fused with the branch. */
		isel->fused_compare = NULL;
		if (next != NULL && next->op == IR_CBR && next->a[0].kind == IR_OPD_VREG &&
		    next->a[0].u.vreg == inst->result && isel->use_count[inst->result] == 1)
			isel->fused_compare = inst;

		ppc_isel_fp_op(isel, inst);
		break;

	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
		p64_fp_convert(isel, inst);
		break;

	case IR_LOAD:
	case IR_STORE:
	case IR_MEMCPY:
	case IR_MEMSET:
		ppc_isel_load_store(isel, inst);
		break;

	case IR_ALLOCA:
		p64_lower_alloca(isel, inst);
		break;

	case IR_STACKSAVE:
		p64_lower_stacksave(isel, inst);
		break;

	case IR_STACKRESTORE:
		p64_lower_stackrestore(isel, inst);
		break;

	case IR_FRAMEADDR:
	case IR_RETADDR:
		zc_error(isel->diag, &inst->loc, "%s is not supported on this target",
			inst->op == IR_FRAMEADDR ? "__builtin_frame_address" : "__builtin_return_address");
		break;

	case IR_CALL:
		p64_isel_call(isel, inst);
		break;

	case IR_VASTART:
		p64_lower_vastart(isel, inst);
		break;

	case IR_VAARG:
		p64_lower_vaarg(isel, inst);
		break;

	case IR_VACOPY:
		p64_lower_vacopy(isel, inst);
		break;

	case IR_VAEND:
		/* Ending a va_list needs no code. */
		break;

	case IR_BR:
	case IR_CBR:
	case IR_UNREACHABLE:
		ppc_isel_branch(isel, inst);
		break;

	case IR_RET:
		p64_lower_return(isel, inst);
		break;

	case IR_SWITCH:
		ppc_isel_switch(isel, inst);
		break;

	case IR_ATOMIC_LOAD:
	case IR_ATOMIC_STORE:
	case IR_ATOMIC_RMW:
	case IR_CMPXCHG:
	case IR_FENCE:
		ppc_isel_atomic(isel, inst);
		break;

	default:
		zc_error(isel->diag, &inst->loc, "the 64-bit PowerPC cannot lower the operation %s yet", ir_op_name(inst->op));
		break;
	}

	state->current_inst = NULL;
}

/*
 * Tells whether a symbol is defined in this module and no other module can replace it at run time.
 *
 * A symbol is bound here when it has a definition and one of these holds: the module cannot go into a shared object (a
 * program's definition is the one the dynamic linker uses), the definition has internal linkage, or it is not exported
 * (hidden, protected or internal visibility).  The linker reaches such a symbol relative to the TOC pointer; any
 * other symbol of a position-independent module is reached through its slot of the global offset table, which the
 * dynamic linker fills in.
 */
static int
p64_symbol_is_bound_here(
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

	/* A module that cannot go into a shared object has the definition the dynamic linker uses. */
	if (!module->may_be_shared)
		return 1;

	/* A static definition cannot be interposed. */
	if (definition->linkage == IR_LINK_INTERNAL)
		return 1;

	/* A definition that is not exported cannot be replaced at run time either. */
	if (definition->visibility == ZC_STV_HIDDEN || definition->visibility == ZC_STV_PROTECTED || definition->visibility == ZC_STV_INTERNAL)
		return 1;

	/* Succeeded: an exported definition of a shared object may be replaced. */
	return 0;
}

/*
 * Puts the address of a symbol plus offset in dest.
 *
 * The usual form is the high half added to r2, then the low half (relative to the TOC pointer).  In
 * position-independent code a symbol that is not bound here (no definition, or an exported one in a module that may go
 * into a shared object) is read from its slot of the global offset table instead: the high half of the slot's offset
 * from r2 is added to r2, and the slot is loaded; the offset is then added to the loaded address.
 */
static void
p64_symbol_address(
	struct ppc_isel *isel,
	cg_reg dest,
	uint32_t symbol,
	int64_t offset)
{
	const struct ir_symbol *definition;
	struct cg_operand slot;

	/* A thread-local object has no address that does not depend on the thread, so it is reached through the thread pointer. */
	definition = ir_symbol_at(isel->module, symbol);
	if (definition->thread_local) {
		p64_lower_tls_address(isel, dest, symbol, offset);
		return;
	}

	/* The address of a symbol that may be somebody else's is in its slot of the table; the slot is the symbol's own, so the offset is added after the load. */
	if (isel->module->pic && !p64_symbol_is_bound_here(isel->module, symbol)) {
		p64_emit3(isel, PPC_ADDIS, p64_reg(dest, 8), p64_reg(PPC_R2, 8), cg_opd_sym(symbol + 1, 0, CG_REF_GOT));
		slot = cg_opd_symmem(symbol + 1, 0, CG_REF_GOT, 8);
		slot.u.mem.base = dest;
		p64_emit2(isel, PPC_LOAD, p64_reg(dest, 8), slot);
		if (offset != 0)
			p64_add_immediate(isel, dest, dest, offset);

		return;
	}

	/* The two halves relative to the TOC pointer; the symbol operands count from 1. */
	p64_emit3(isel, PPC_ADDIS, p64_reg(dest, 8), p64_reg(PPC_R2, 8), cg_opd_sym(symbol + 1, offset, CG_REF_PCREL));
	p64_emit3(isel, PPC_ADDI, p64_reg(dest, 8), p64_reg(dest, 8), cg_opd_sym(symbol + 1, offset, CG_REF_PCREL));
}

/*
 * Puts the address of a thread-local symbol plus offset in dest.
 *
 * The thread pointer is r13 and the thread-local blocks are above it (variant I).  A module that may go into a shared
 * object asks __tls_get_addr for the address (general-dynamic): the two halves of the symbol's pair of words in the
 * table are added to r2 in r3, and the call returns the address in r3.  Any other module reaches a symbol it defines
 * with a constant offset from r13 (local-exec: addis, addi).  A symbol it does not define has its offset in a word of
 * the table that the linker knows by the symbol's name, which is read through r2 and added to r13 by an add that
 * the symbol's name marks (initial-exec).  When the linker makes a static executable it rewrites the last two to the
 * first, and in the dynamic sequence the call and the nop after it are what it rewrites.
 *
 * Values referenced: [ELFV2] 3.7.3.1 to 3.7.3.3 (the general-dynamic, initial-exec and local-exec sequences and the
 * @got@tlsgd, @got@tprel, @tprel and @tls modifiers), and 3.7.4 (the rewrite of the sequences by the linker).
 */
static void
p64_lower_tls_address(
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
		p64_emit3(isel, PPC_ADDIS, p64_reg(PPC_R3, 8), p64_reg(PPC_R2, 8), cg_opd_sym(symbol + 1, 0, CG_REF_TLS_GD));
		p64_emit3(isel, PPC_ADDI, p64_reg(PPC_R3, 8), p64_reg(PPC_R3, 8), cg_opd_sym(symbol + 1, 0, CG_REF_TLS_GD));

		/* The call's first operand names the thread-local symbol; the text of the call names the function. */
		call = p64_append(isel, PPC_BL, 2);
		call->op[0] = cg_opd_sym(symbol + 1, 0, CG_REF_TLS_GD);
		call->op[1] = p64_imm((int64_t)(1U | (P64_MIN_CALL_AREA << P64_PACK_PSA_SHIFT)));
		isel->out->has_calls = 1;

		/* The word after the call is where the linker puts the restore of r2. */
		p64_append(isel, PPC_NOP_AFTER_CALL, 0);
		p64_emit2(isel, PPC_MR, p64_reg(dest, 8), p64_reg(PPC_R3, 8));
		if (offset != 0)
			p64_add_immediate(isel, dest, dest, offset);

		return;
	}

	/* Local-exec: the symbol is in this executable, so its offset from the thread pointer is a constant of the link. */
	if (definition->defined) {
		p64_emit3(isel, PPC_ADDIS, p64_reg(dest, 8), p64_reg(PPC_R13, 8), cg_opd_sym(symbol + 1, offset, CG_REF_TLS_LE));
		p64_emit3(isel, PPC_ADDI, p64_reg(dest, 8), p64_reg(dest, 8), cg_opd_sym(symbol + 1, offset, CG_REF_TLS_LE));
		return;
	}

	/* Initial-exec: the offset is read from the symbol's word of the table, and added to the thread pointer by an add that names the symbol. */
	word = p64_new_gpr(isel);
	p64_emit3(isel, PPC_ADDIS, p64_reg(word, 8), p64_reg(PPC_R2, 8), cg_opd_sym(symbol + 1, 0, CG_REF_TLS_IE));
	slot = cg_opd_symmem(symbol + 1, 0, CG_REF_TLS_IE, 8);
	slot.u.mem.base = word;
	p64_emit2(isel, PPC_LOAD, p64_reg(word, 8), slot);
	p64_emit3(isel, PPC_ADD, p64_reg(dest, 8), p64_reg(word, 8), cg_opd_sym(symbol + 1, 0, CG_REF_TLS_IE));
	if (offset != 0)
		p64_add_immediate(isel, dest, dest, offset);
}

/* Makes dest hold base plus a constant: one addi when it fits 16 bits, else the constant in a register and an add. */
static void
p64_add_immediate(
	struct ppc_isel *isel,
	cg_reg dest,
	cg_reg base,
	int64_t value)
{
	cg_reg constant;

	/* A constant of 16 signed bits is the immediate of the addi. */
	if (value >= P64_DISP_MIN && value <= P64_DISP_MAX) {
		p64_emit3(isel, PPC_ADDI, p64_reg(dest, 8), p64_reg(base, 8), p64_imm(value));
		return;
	}

	/* A larger constant is made in a register first. */
	constant = ppc_isel_constant(isel, (uint64_t)value, 8);
	p64_emit3(isel, PPC_ADD, p64_reg(dest, 8), p64_reg(base, 8), p64_reg(constant, 8));
}

/* Returns a register that holds the value of an operand of an integer type: a register, a constant or a symbol's address. */
static cg_reg
p64_value(
	struct ppc_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	cg_reg reg;
	unsigned size;

	/* Takes the value by what the operand is. */
	switch (operand->kind) {
	case IR_OPD_VREG:
		reg = isel->vreg_map[operand->u.vreg];
		if (reg == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "value that has no register");
		break;

	case IR_OPD_IMM:
		/* A constant is its low bits, as a signed value of the type. */
		size = 4;
		if (type == IR_I64)
			size = 8;

		reg = ppc_isel_constant(isel, (uint64_t)p64_sext(operand->u.imm, ir_type_size(type) * 8), size);
		break;

	case IR_OPD_GLOBAL:
		reg = p64_new_gpr(isel);
		p64_symbol_address(isel, reg, operand->u.global.symbol, operand->u.global.offset);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that is no value");
		reg = CG_REG_NONE;
		break;
	}

	/* Succeeded: the register. */
	return reg;
}

/*
 * Returns a register that holds an integer extended to a doubleword as the
 * calling convention wants an argument or a result: a narrow value by the
 * signedness of its C type (a value of unknown signedness is signed).
 */
static cg_reg
p64_extended_value(
	struct ppc_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type,
	enum ir_ext ext)
{
	cg_reg source;
	cg_reg dest;
	unsigned bits;

	bits = ir_type_size(type) * 8;

	/* A doubleword needs no extension. */
	if (bits >= 64)
		return p64_value(isel, operand, type);

	/* A constant is extended now. */
	if (operand->kind == IR_OPD_IMM) {
		if (ext == IR_EXT_ZERO)
			return ppc_isel_constant(isel, p64_zext(operand->u.imm, bits), 8);

		return ppc_isel_constant(isel, (uint64_t)p64_sext(operand->u.imm, bits), 8);
	}

	/* The upper bits of a narrow register are undefined, so they are cleared or filled from the sign. */
	source = p64_value(isel, operand, type);
	dest = p64_new_gpr(isel);
	if (ext == IR_EXT_ZERO) {
		if (bits < 32)
			p64_emit4(isel, PPC_RLWINM, p64_reg(dest, 4), p64_reg(source, 4), p64_imm(0), p64_imm((int64_t)(((32 - bits) << 8) | 31)));
		else
			p64_emit4(isel, PPC_RLDICL, p64_reg(dest, 8), p64_reg(source, 4), p64_imm(0), p64_imm(32));
	} else if (bits == 8) {
		p64_emit2(isel, PPC_EXTSB, p64_reg(dest, 4), p64_reg(source, 4));
	} else if (bits == 16) {
		p64_emit2(isel, PPC_EXTSH, p64_reg(dest, 4), p64_reg(source, 4));
	} else {
		p64_emit2(isel, PPC_EXTSW, p64_reg(dest, 8), p64_reg(source, 4));
	}

	/* Succeeded: the extended value. */
	return dest;
}

/* Returns the place at a register plus a displacement. */
static struct p64_place
p64_place_of_register(
	cg_reg base,
	int64_t disp)
{
	struct p64_place place;

	place.base = base;
	place.slot = -1;
	place.disp = disp;

	/* Succeeded: the place. */
	return place;
}

/* Returns the place in a frame slot plus a displacement. */
static struct p64_place
p64_place_of_slot(
	int32_t slot,
	int64_t disp)
{
	struct p64_place place;

	place.base = CG_REG_NONE;
	place.slot = slot;
	place.disp = disp;

	/* Succeeded: the place. */
	return place;
}

/* Returns the place an address operand names, plus an offset: a slot that was folded, a register, a constant address or a symbol. */
static struct p64_place
p64_place_of_operand(
	struct ppc_isel *isel,
	const struct ir_operand *operand,
	int64_t offset)
{
	const struct ir_inst *definition;
	struct p64_place place;
	cg_reg reg;

	/* A slot address that was folded names the slot itself. */
	if (operand->kind == IR_OPD_VREG && isel->folded_address[operand->u.vreg] != NULL) {
		definition = isel->folded_address[operand->u.vreg];
		place = p64_place_of_slot(isel->slot_map[definition->slot], offset);
		return place;
	}

	/* Any other operand is a value of the pointer type. */
	reg = p64_value(isel, operand, IR_I64);
	place = p64_place_of_register(reg, offset);

	/* Succeeded: the place. */
	return place;
}

/*
 * Returns the memory operand of an access of size bytes at the place plus a delta.
 *
 * The displacement of an access is 16 signed bits, and for a doubleword access
 * (the DS form) a multiple of 4; a place that is not so is added to its base first.
 */
static struct cg_operand
p64_memory(
	struct ppc_isel *isel,
	const struct p64_place *place,
	int64_t delta,
	unsigned size)
{
	struct cg_operand memory;
	cg_reg adjusted;
	int64_t displacement;
	int fits;

	displacement = place->disp + delta;

	/* The displacement reaches every byte of the access, and a doubleword access wants a multiple of 4. */
	fits = 1;
	if (displacement < P64_DISP_MIN || displacement + (int64_t)size - 1 > P64_DISP_MAX)
		fits = 0;

	if (fits && size == 8 && ((uint64_t)displacement & 3U) != 0)
		fits = 0;

	/* The offset of a slot is known after the frame layout, which keeps a slot of 4-byte alignment on a multiple of 4. */
	if (fits && place->slot >= 0 && size == 8 && cg_slot_at(isel->out, (uint32_t)place->slot)->align < 4)
		fits = 0;

	if (fits) {
		if (place->slot >= 0)
			memory = cg_opd_slot((uint32_t)place->slot, displacement, size);
		else
			memory = cg_opd_mem(place->base, CG_REG_NONE, 1, displacement, size);

		/* Succeeded: the memory operand. */
		return memory;
	}

	/* The sum of the base and the displacement is made in a register. */
	adjusted = p64_address_of_place(isel, place, delta);
	memory = cg_opd_mem(adjusted, CG_REG_NONE, 1, 0, size);

	/* Succeeded: the memory operand on the sum. */
	return memory;
}

/* Returns a new register that holds the address of the place plus a delta. */
static cg_reg
p64_address_of_place(
	struct ppc_isel *isel,
	const struct p64_place *place,
	int64_t delta)
{
	cg_reg address;

	/* The address of a slot is an addi on the slot; the frame layout resolves its offset. */
	address = p64_new_gpr(isel);
	if (place->slot >= 0)
		p64_emit2(isel, PPC_ADDI, p64_reg(address, 8), cg_opd_slot((uint32_t)place->slot, place->disp + delta, 8));
	else
		p64_add_immediate(isel, address, place->base, place->disp + delta);

	/* Succeeded: the register. */
	return address;
}

/* Calls memcpy: r3 and r4 get the two addresses and r5 the size, and the call is followed by the word the linker may rewrite. */
static void
p64_runtime_call(
	struct ppc_isel *isel,
	const char *name,
	cg_reg first,
	cg_reg second,
	uint64_t size)
{
	struct cg_inst *call;
	cg_reg constant;
	uint32_t symbol;

	/* The arguments are copied into the argument registers. */
	p64_emit2(isel, PPC_MR, p64_reg(PPC_R3, 8), p64_reg(first, 8));
	p64_emit2(isel, PPC_MR, p64_reg(PPC_R4, 8), p64_reg(second, 8));
	constant = ppc_isel_constant(isel, size, 8);
	p64_emit2(isel, PPC_MR, p64_reg(PPC_R5, 8), p64_reg(constant, 8));

	/* The call reads the three registers named in its packed operand and reserves the least save area. */
	symbol = ir_module_runtime_symbol(isel->module, name);
	call = p64_append(isel, PPC_BL, 2);
	call->op[0] = cg_opd_sym(symbol + 1, 0, CG_REF_CALL);
	call->op[1] = p64_imm((int64_t)(3U | (P64_MIN_CALL_AREA << P64_PACK_PSA_SHIFT)));
	isel->out->has_calls = 1;
	if (isel->max_call_stack < P64_MIN_CALL_AREA)
		isel->max_call_stack = P64_MIN_CALL_AREA;

	p64_append(isel, PPC_NOP_AFTER_CALL, 0);
}

/* Returns the size of the next piece of a block copy: the widest that the alignment and the bytes left allow (the pieces shrink, so each starts at a multiple of its size). */
static unsigned
p64_piece_size(
	uint64_t remaining,
	unsigned align)
{
	unsigned piece;

	/* The widest piece is a doubleword, and no wider than the alignment. */
	piece = 8;
	while (piece > 1) {
		if (piece <= align && piece <= remaining)
			break;

		piece = piece / 2;
	}

	/* Succeeded: 1, 2, 4 or 8. */
	return piece;
}

/*
 * Copies size bytes between two places that are aligned to align.
 *
 * A block of at most 32 bytes is copied by loads and stores of pieces, a
 * larger block by memcpy.
 */
static void
p64_copy(
	struct ppc_isel *isel,
	const struct p64_place *dest,
	const struct p64_place *source,
	uint64_t size,
	unsigned align)
{
	cg_reg temporary;
	cg_reg dest_address;
	cg_reg source_address;
	uint64_t offset;
	unsigned piece;
	unsigned register_size;

	/* A large block is copied by the library. */
	if (size > P64_INLINE_COPY_LIMIT) {
		dest_address = p64_address_of_place(isel, dest, 0);
		source_address = p64_address_of_place(isel, source, 0);
		p64_runtime_call(isel, "memcpy", dest_address, source_address, size);
		return;
	}

	/* A small block is copied piece by piece through a register. */
	offset = 0;
	while (offset < size) {
		piece = p64_piece_size(size - offset, align);
		register_size = 4;
		if (piece == 8)
			register_size = 8;

		temporary = p64_new_gpr(isel);
		p64_emit2(isel, PPC_LOAD, p64_reg(temporary, register_size), p64_memory(isel, source, (int64_t)offset, piece));
		p64_emit2(isel, PPC_STORE, p64_memory(isel, dest, (int64_t)offset, piece), p64_reg(temporary, register_size));
		offset += piece;
	}
}

/*
 * Loads size bytes (1 to 8) of an object into a general register.
 *
 * The bytes are the low bytes of the register (right-justified) or, when
 * left is set, its high bytes with zeros below.  A size that is no
 * power of two is read in pieces of 4, 2 and 1 bytes so that nothing past the
 * object is touched.
 */
static void
p64_load_part(
	struct ppc_isel *isel,
	cg_reg dest,
	const struct p64_place *place,
	uint64_t value_offset,
	unsigned size,
	int left)
{
	cg_reg accumulator;
	cg_reg piece_reg;
	cg_reg shifted;
	cg_reg joined;
	uint64_t offset;
	unsigned piece;
	unsigned shift;
	unsigned remaining;
	unsigned register_size;
	int whole;

	/* One load reads a whole power-of-two size that is not moved to the high bytes. */
	whole = 0;
	if (size == 8 || size == 4 || size == 2 || size == 1)
		whole = 1;

	if (whole && left && size < 8)
		whole = 0;

	if (whole) {
		register_size = 4;
		if (size == 8)
			register_size = 8;

		p64_emit2(isel, PPC_LOAD, p64_reg(dest, register_size), p64_memory(isel, place, (int64_t)value_offset, size));
		return;
	}

	/* Any other size is read as pieces from the first byte, each shifted above what came before. */
	accumulator = CG_REG_NONE;
	offset = 0;
	remaining = size;
	while (remaining > 0) {
		piece = 1;
		if (remaining >= 4)
			piece = 4;
		else if (remaining >= 2)
			piece = 2;

		piece_reg = p64_new_gpr(isel);
		p64_emit2(isel, PPC_LOAD, p64_reg(piece_reg, 4), p64_memory(isel, place, (int64_t)(value_offset + offset), piece));
		if (accumulator == CG_REG_NONE) {
			accumulator = piece_reg;
		} else {
			shifted = p64_new_gpr(isel);
			joined = p64_new_gpr(isel);
			p64_emit4(isel, PPC_RLDICR, p64_reg(shifted, 8), p64_reg(accumulator, 8), p64_imm(8 * (int64_t)piece), p64_imm(63 - 8 * (int64_t)piece));
			p64_emit3(isel, PPC_OR, p64_reg(joined, 8), p64_reg(shifted, 8), p64_reg(piece_reg, 8));
			accumulator = joined;
		}

		offset += piece;
		remaining -= piece;
	}

	/* A value that sits in the high bytes is moved up. */
	if (left) {
		shift = 8 * (8 - size);
		p64_emit4(isel, PPC_RLDICR, p64_reg(dest, 8), p64_reg(accumulator, 8), p64_imm((int64_t)shift), p64_imm(63 - (int64_t)shift));
	} else {
		p64_emit2(isel, PPC_MR, p64_reg(dest, 8), p64_reg(accumulator, 8));
	}
}

/*
 * Stores size bytes (1 to 8) of a general register into an object: the low
 * bytes of the register, or its high bytes when left is set.
 *
 * A size that is no power of two is written as pieces of 4, 2 and 1 bytes,
 * each shifted down out of the register, so that nothing past the object is
 * touched.
 */
static void
p64_store_part(
	struct ppc_isel *isel,
	const struct p64_place *place,
	uint64_t value_offset,
	unsigned size,
	cg_reg source,
	int left)
{
	cg_reg right;
	cg_reg piece_reg;
	uint64_t offset;
	unsigned piece;
	unsigned remaining;
	unsigned shift;

	/* One store writes a whole doubleword. */
	if (size == 8) {
		p64_emit2(isel, PPC_STORE, p64_memory(isel, place, (int64_t)value_offset, 8), p64_reg(source, 8));
		return;
	}

	/* One store writes a whole power-of-two size from the low bytes. */
	if ((size == 4 || size == 2 || size == 1) && !left) {
		p64_emit2(isel, PPC_STORE, p64_memory(isel, place, (int64_t)value_offset, size), p64_reg(source, 4));
		return;
	}

	/* A value in the high bytes is first moved down to the low bytes. */
	right = source;
	if (left) {
		shift = 8 * (8 - size);
		right = p64_new_gpr(isel);
		p64_emit4(isel, PPC_RLDICL, p64_reg(right, 8), p64_reg(source, 8), p64_imm(64 - (int64_t)shift), p64_imm((int64_t)shift));
	}

	/* Writes the pieces from the first byte of the object; each is the next bytes down in the register. */
	offset = 0;
	remaining = size;
	while (remaining > 0) {
		piece = 1;
		if (remaining >= 4)
			piece = 4;
		else if (remaining >= 2)
			piece = 2;

		shift = 8 * (remaining - piece);
		piece_reg = right;
		if (shift != 0) {
			piece_reg = p64_new_gpr(isel);
			p64_emit4(isel, PPC_RLDICL, p64_reg(piece_reg, 8), p64_reg(right, 8), p64_imm(64 - (int64_t)shift), p64_imm((int64_t)shift));
		}

		p64_emit2(isel, PPC_STORE, p64_memory(isel, place, (int64_t)(value_offset + offset), piece), p64_reg(piece_reg, 4));
		offset += piece;
		remaining -= piece;
	}
}

/* Loads a float or a double of an object of the given alignment into a floating register. */
static void
p64_load_fpr(
	struct ppc_isel *isel,
	cg_reg dest,
	const struct p64_place *place,
	uint64_t value_offset,
	unsigned size,
	unsigned align)
{
	struct cg_operand memory;
	uint32_t opcode;

	/* A float is lfs, a double lfd; an object below the alignment of a word is read in words. */
	opcode = PPC_LFD;
	if (size == 4)
		opcode = PPC_LFS;

	memory = p64_memory(isel, place, (int64_t)value_offset, size);
	if (align < 4)
		ppc_isel_unaligned_float(isel, dest, memory, size, 1);
	else
		p64_emit2(isel, opcode, p64_reg(dest, size), memory);
}

/* Stores a float or a double from a floating register into an object of the given alignment. */
static void
p64_store_fpr(
	struct ppc_isel *isel,
	const struct p64_place *place,
	uint64_t value_offset,
	unsigned size,
	cg_reg source,
	unsigned align)
{
	struct cg_operand memory;
	uint32_t opcode;

	/* A float is stfs, a double stfd; an object below the alignment of a word is written in words. */
	opcode = PPC_STFD;
	if (size == 4)
		opcode = PPC_STFS;

	memory = p64_memory(isel, place, (int64_t)value_offset, size);
	if (align < 4)
		ppc_isel_unaligned_float(isel, source, memory, size, 0);
	else
		p64_emit2(isel, opcode, memory, p64_reg(source, size));
}

/* Moves the bits of a float or a double from a floating register to a general register through memory: a float lands in the low word. */
static void
p64_fpr_to_gpr(
	struct ppc_isel *isel,
	cg_reg dest,
	cg_reg source,
	unsigned size)
{
	struct p64_place place;

	/* Writes the value to the temporary slot and reads it back as an integer. */
	place = p64_place_of_slot(p64_temp_slot(isel), 0);
	p64_store_fpr(isel, &place, 0, size, source, 8);
	if (size == 4)
		p64_emit2(isel, PPC_LOAD, p64_reg(dest, 4), p64_memory(isel, &place, 0, 4));
	else
		p64_emit2(isel, PPC_LOAD, p64_reg(dest, 8), p64_memory(isel, &place, 0, 8));
}

/* Moves the bits of a float or a double from a general register to a floating register through memory. */
static void
p64_gpr_to_fpr(
	struct ppc_isel *isel,
	cg_reg dest,
	cg_reg source,
	unsigned size)
{
	struct p64_place place;

	/* Writes the low word or the doubleword to the temporary slot and reads it back as a floating value. */
	place = p64_place_of_slot(p64_temp_slot(isel), 0);
	if (size == 4)
		p64_emit2(isel, PPC_STORE, p64_memory(isel, &place, 0, 4), p64_reg(source, 4));
	else
		p64_emit2(isel, PPC_STORE, p64_memory(isel, &place, 0, 8), p64_reg(source, 8));

	p64_load_fpr(isel, dest, &place, 0, size, 8);
}

/*
 * Tells whether a register part holds the bytes at the high end of its
 * register: the last doubleword of an aggregate larger than a doubleword.
 * A whole value smaller than a doubleword, and every element of a complex
 * value, sits in the low bytes.
 */
static int
p64_part_is_left(
	const struct ir_agg *agg,
	const struct p64_part *part)
{
	/* A complex value is separate scalars. */
	if (agg != NULL && (agg->flags & IR_AGG_COMPLEX) != 0)
		return 0;

	/* A whole part of a doubleword fills the register. */
	if (part->size >= 8)
		return 0;

	/* A part that starts the value is the whole value, which is smaller than a doubleword. */
	if (part->value_offset == 0)
		return 0;

	/* Succeeded: the tail of a larger aggregate. */
	return 1;
}

/*
 * Finds the bytes of an aggregate that are in the parameter save area, other than a complex value:
 * where they start in the aggregate, how many are real, how far above the
 * start of its doubleword they sit (a value smaller than a doubleword is at
 * the high end of it), and the alignment both ends share.
 */
static void
p64_tail_of(
	const struct ir_agg *agg,
	const struct p64_arg_loc *loc,
	uint64_t *value_offset,
	uint64_t *size,
	int64_t *dest_adjust,
	unsigned *align)
{
	uint64_t rounded;

	/* The save area holds the last psa_size bytes of the size rounded up to a doubleword. */
	rounded = (agg->size + 7) / 8 * 8;
	*value_offset = rounded - loc->psa_size;
	*size = agg->size - *value_offset;

	/* A value smaller than a doubleword is at the high end of it; the size is a multiple of the alignment, so the alignment holds there too. */
	*dest_adjust = 0;
	*align = agg->align;
	if (*align > 8)
		*align = 8;

	if (*align == 0)
		*align = 1;

	if (agg->size < 8)
		*dest_adjust = (int64_t)(8 - agg->size);
}

/*
 * Puts the register parts of an aggregate argument into their registers, and
 * records the general ones in gpr_mask (bit n is r(3 + n)).
 */
static void
p64_send_parts(
	struct ppc_isel *isel,
	const struct p64_arg_loc *loc,
	const struct ir_agg *agg,
	const struct p64_place *source,
	unsigned *gpr_mask)
{
	const struct p64_part *part;
	unsigned number;

	/* Each part is a register's worth of the object: a floating member or up to a doubleword. */
	for (number = 0;
	     number < loc->part_count;
	     number++) {
		part = &loc->parts[number];
		if (part->is_fpr) {
			p64_load_fpr(isel, PPC_F0 + part->reg, source, part->value_offset, part->size, agg->align);
		} else {
			p64_load_part(isel, (cg_reg)part->reg, source, part->value_offset, part->size, p64_part_is_left(agg, part));
			*gpr_mask |= 1U << (part->reg - 3);
		}
	}
}

/* Copies the part of an aggregate argument that does not fit in registers into the parameter save area of the call. */
static void
p64_send_tail(
	struct ppc_isel *isel,
	const struct p64_arg_loc *loc,
	const struct ir_agg *agg,
	const struct p64_place *source)
{
	struct p64_place source_part;
	struct p64_place dest;
	uint64_t value_offset;
	uint64_t size;
	uint64_t element_size;
	uint64_t first_element;
	uint64_t element;
	int64_t adjust;
	unsigned align;

	/* A complex value in the area has an element in each doubleword, at the high end of it. */
	if ((agg->flags & IR_AGG_COMPLEX) != 0) {
		element_size = agg->size / 2;
		first_element = 2 - loc->psa_size / 8;
		for (element = first_element;
		     element < 2;
		     element++) {
			source_part = *source;
			source_part.disp += (int64_t)(element * element_size);
			dest = p64_place_of_register(PPC_R1, P64_PSA_BASE + (int64_t)loc->psa_offset + (int64_t)((element - first_element) * 8) + (int64_t)(8 - element_size));
			p64_copy(isel, &dest, &source_part, element_size, (unsigned)element_size);
		}

		return;
	}

	/* The tail of any other aggregate is a block of bytes. */
	p64_tail_of(agg, loc, &value_offset, &size, &adjust, &align);
	source_part = *source;
	source_part.disp += (int64_t)value_offset;
	dest = p64_place_of_register(PPC_R1, P64_PSA_BASE + (int64_t)loc->psa_offset + adjust);
	p64_copy(isel, &dest, &source_part, size, align);
}

/* Stores a scalar argument that travels in the parameter save area. */
static void
p64_send_stack_scalar(
	struct ppc_isel *isel,
	const struct ir_call_arg *arg,
	const struct p64_arg_loc *loc)
{
	struct p64_place dest;
	cg_reg value;
	unsigned size;

	dest = p64_place_of_register(PPC_R1, P64_PSA_BASE + (int64_t)loc->psa_offset);

	/* An integer is stored as the extended doubleword. */
	if (ir_type_is_int(arg->type)) {
		value = p64_extended_value(isel, &arg->value, arg->type, arg->ext);
		p64_emit2(isel, PPC_STORE, p64_memory(isel, &dest, 0, 8), p64_reg(value, 8));
		return;
	}

	/* A double fills the doubleword, a float is the low word of it. */
	size = ir_type_size(arg->type);
	value = isel->vreg_map[arg->value.u.vreg];
	p64_store_fpr(isel, &dest, 8 - size, size, value, 8);
}

/* Puts a scalar argument that travels in registers into them. */
static void
p64_send_register_scalar(
	struct ppc_isel *isel,
	const struct ir_call_arg *arg,
	const struct p64_arg_loc *loc,
	unsigned *gpr_mask)
{
	const struct p64_part *part;
	cg_reg value;
	unsigned number;
	unsigned size;

	/* An integer goes to its register, extended. */
	if (ir_type_is_int(arg->type)) {
		part = &loc->parts[0];
		value = p64_extended_value(isel, &arg->value, arg->type, arg->ext);
		p64_emit2(isel, PPC_MR, p64_reg((cg_reg)part->reg, 8), p64_reg(value, 8));
		*gpr_mask |= 1U << (part->reg - 3);
		return;
	}

	/* A float or a double goes to the floating register, and to the general register too when the call has no prototype. */
	size = ir_type_size(arg->type);
	value = isel->vreg_map[arg->value.u.vreg];
	for (number = 0;
	     number < loc->part_count;
	     number++) {
		part = &loc->parts[number];
		if (part->is_fpr) {
			p64_emit2(isel, PPC_FMR, p64_reg(PPC_F0 + part->reg, size), p64_reg(value, size));
		} else {
			p64_fpr_to_gpr(isel, (cg_reg)part->reg, value, size);
			*gpr_mask |= 1U << (part->reg - 3);
		}
	}
}

/* Takes the result of a call out of the registers it came back in. */
static void
p64_take_result(
	struct ppc_isel *isel,
	const struct ir_inst *inst,
	const struct p64_arg_loc *ret)
{
	const struct ir_call *call;
	const struct p64_part *part;
	struct p64_place place;
	cg_reg result;
	unsigned number;
	unsigned size;

	call = inst->call;

	/* A call with no result, or whose result the callee wrote to memory, has nothing to take. */
	if (call->ret_type == IR_VOID || ret->by_hidden_pointer)
		return;

	/* An aggregate comes back in registers that are stored into the memory the call names. */
	if (call->ret_type == IR_BLK) {
		place = p64_place_of_operand(isel, &call->ret_address, 0);
		for (number = 0;
		     number < ret->part_count;
		     number++) {
			part = &ret->parts[number];
			if (part->is_fpr)
				p64_store_fpr(isel, &place, part->value_offset, part->size, PPC_F0 + part->reg, call->ret_agg->align);
			else
				p64_store_part(isel, &place, part->value_offset, part->size, (cg_reg)part->reg, p64_part_is_left(call->ret_agg, part));
		}

		return;
	}

	/* An unused scalar result is dropped. */
	if (inst->result == 0)
		return;

	/* A float, a double or an integer is copied out of f1 or r3. */
	result = isel->vreg_map[inst->result];
	size = ir_type_size(call->ret_type);
	if (ir_type_is_float(call->ret_type)) {
		p64_emit2(isel, PPC_FMR, p64_reg(result, size), p64_reg(PPC_F1, size));
	} else {
		if (size < 8)
			size = 4;

		p64_emit2(isel, PPC_MR, p64_reg(result, size), p64_reg(PPC_R3, size));
	}
}

/* Stores the register parts of an incoming aggregate parameter into the object that holds it. */
static void
p64_receive_parts(
	struct ppc_isel *isel,
	const struct p64_arg_loc *loc,
	const struct ir_agg *agg,
	const struct p64_place *dest)
{
	const struct p64_part *part;
	unsigned number;

	/* Each part is a register's worth of the object. */
	for (number = 0;
	     number < loc->part_count;
	     number++) {
		part = &loc->parts[number];
		if (part->is_fpr)
			p64_store_fpr(isel, dest, part->value_offset, part->size, PPC_F0 + part->reg, agg->align);
		else
			p64_store_part(isel, dest, part->value_offset, part->size, (cg_reg)part->reg, p64_part_is_left(agg, part));
	}
}

/* Copies the part of an incoming aggregate parameter that is in the caller's parameter save area into the object that holds it. */
static void
p64_receive_tail(
	struct ppc_isel *isel,
	const struct p64_arg_loc *loc,
	const struct ir_agg *agg,
	const struct p64_place *dest)
{
	struct p64_place source;
	struct p64_place dest_part;
	uint64_t value_offset;
	uint64_t size;
	uint64_t element_size;
	uint64_t first_element;
	uint64_t element;
	int64_t adjust;
	unsigned align;

	/* Nothing is in the save area. */
	if (!loc->in_psa)
		return;

	/* A complex value in the area has an element in each doubleword, at the high end of it. */
	if ((agg->flags & IR_AGG_COMPLEX) != 0) {
		element_size = agg->size / 2;
		first_element = 2 - loc->psa_size / 8;
		for (element = first_element;
		     element < 2;
		     element++) {
			source = p64_place_of_slot(p64_entry_args_slot(isel), (int64_t)loc->psa_offset + (int64_t)((element - first_element) * 8) + (int64_t)(8 - element_size));
			dest_part = *dest;
			dest_part.disp += (int64_t)(element * element_size);
			p64_copy(isel, &dest_part, &source, element_size, (unsigned)element_size);
		}

		return;
	}

	/* The tail of any other aggregate is a block of bytes. */
	p64_tail_of(agg, loc, &value_offset, &size, &adjust, &align);
	source = p64_place_of_slot(p64_entry_args_slot(isel), (int64_t)loc->psa_offset + adjust);
	dest_part = *dest;
	dest_part.disp += (int64_t)value_offset;
	p64_copy(isel, &dest_part, &source, size, align);
}

/* Copies a scalar parameter out of its register or its place in the caller's parameter save area. */
static void
p64_receive_scalar(
	struct ppc_isel *isel,
	const struct ir_param *param,
	const struct p64_arg_loc *loc)
{
	const struct p64_part *part;
	struct p64_place place;
	cg_reg dest;
	unsigned size;
	unsigned register_size;

	dest = isel->vreg_map[param->vreg];
	size = ir_type_size(param->type);

	/* An integer comes in a general register or in the low bytes of a doubleword of the area. */
	if (ir_type_is_int(param->type)) {
		register_size = 4;
		if (size == 8)
			register_size = 8;

		if (loc->part_count > 0) {
			part = &loc->parts[0];
			p64_emit2(isel, PPC_MR, p64_reg(dest, register_size), p64_reg((cg_reg)part->reg, register_size));
		} else {
			place = p64_place_of_slot(p64_entry_args_slot(isel), (int64_t)loc->psa_offset + (int64_t)(8 - size));
			p64_emit2(isel, PPC_LOAD, p64_reg(dest, register_size), p64_memory(isel, &place, 0, size));
		}

		return;
	}

	/* A float or a double comes in a floating register, in a general register (its bits) or in the area. */
	if (loc->part_count > 0) {
		part = &loc->parts[0];
		if (part->is_fpr)
			p64_emit2(isel, PPC_FMR, p64_reg(dest, size), p64_reg(PPC_F0 + part->reg, size));
		else
			p64_gpr_to_fpr(isel, dest, (cg_reg)part->reg, size);

		return;
	}

	place = p64_place_of_slot(p64_entry_args_slot(isel), (int64_t)loc->psa_offset);
	p64_load_fpr(isel, dest, &place, 8 - size, size, 8);
}

/*
 * Lowers a return: an aggregate is loaded into the result registers or copied to the caller's
 * buffer, any other value is the shared core's.
 */
static void
p64_lower_return(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_func *func;
	const struct p64_arg_loc *ret;
	const struct p64_part *part;
	struct p64_place source;
	struct p64_place dest;
	unsigned number;
	unsigned mask;

	func = isel->func;

	/* A return of anything but an aggregate is the shared core's. */
	if (func->ret_type != IR_BLK) {
		ppc_isel_branch(isel, inst);
		return;
	}

	ret = &isel->params.p64.ret;
	mask = 0;
	source = p64_place_of_operand(isel, &inst->a[0], 0);

	if (ret->by_hidden_pointer) {
		/* The aggregate is copied to the buffer the caller gave, and its address goes back in r3. */
		dest = p64_place_of_register(isel->hidden_return, 0);
		p64_copy(isel, &dest, &source, func->ret_agg->size, func->ret_agg->align);
		p64_emit2(isel, PPC_MR, p64_reg(PPC_R3, 8), p64_reg(isel->hidden_return, 8));
		mask = 1;
	} else {
		/* The aggregate is loaded into the registers its parts name. */
		for (number = 0;
		     number < ret->part_count;
		     number++) {
			part = &ret->parts[number];
			if (part->is_fpr) {
				p64_load_fpr(isel, PPC_F0 + part->reg, &source, part->value_offset, part->size, func->ret_agg->align);
				mask |= 4U << (part->reg - 1);
			} else {
				p64_load_part(isel, (cg_reg)part->reg, &source, part->value_offset, part->size, p64_part_is_left(func->ret_agg, part));
				mask |= 1U << (part->reg - 3);
			}
		}
	}

	/* The return reads the registers the result is in. */
	p64_emit1(isel, PPC_BLR, p64_imm((int64_t)mask));
}

/* Lowers a copy of a float or a double between registers. */
static void
p64_lower_copy_float(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	unsigned size;

	/* A floating value can only be copied from a register. */
	if (inst->a[0].kind != IR_OPD_VREG) {
		p64_error(isel, "the 64-bit PowerPC copies a floating value from a register only");
		return;
	}

	result = isel->vreg_map[inst->result];
	source = isel->vreg_map[inst->a[0].u.vreg];
	size = ir_type_size(inst->type);
	p64_emit2(isel, PPC_FMR, p64_reg(result, size), p64_reg(source, size));
}

/* Lowers a float or double constant: its bits are made in a general register and moved through memory. */
static void
p64_lower_constant_float(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg bits;
	unsigned size;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);

	/* The bits of the object are the low 32 bits of a float and all 64 of a double. */
	if (size == 4)
		bits = ppc_isel_constant(isel, (uint64_t)p64_sext(inst->imm_low, 32), 4);
	else
		bits = ppc_isel_constant(isel, inst->imm_low, 8);

	p64_gpr_to_fpr(isel, result, bits, size);
}

/* Lowers a stack allocation: the size rounded up to 16 is taken from r1 with the back chain kept, and the block starts above the outgoing arguments. */
static void
p64_lower_alloca(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct p64_place chain;
	cg_reg result;
	cg_reg total;
	cg_reg size_reg;
	cg_reg back_chain;
	uint64_t extra;
	unsigned align;
	unsigned bits;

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
		total = ppc_isel_constant(isel, cg_align_up(inst->a[0].u.imm + extra, 16), 8);
	} else {
		size_reg = p64_value(isel, &inst->a[0], IR_I64);
		total = p64_new_gpr(isel);
		p64_add_immediate(isel, total, size_reg, (int64_t)(15 + extra));
		p64_emit4(isel, PPC_RLDICR, p64_reg(total, 8), p64_reg(total, 8), p64_imm(0), p64_imm(59));
	}

	/* Moves r1 down by the size, and writes the back chain at the new r1 so that it stays whole. */
	chain = p64_place_of_register(PPC_R1, 0);
	back_chain = p64_new_gpr(isel);
	p64_emit2(isel, PPC_LOAD, p64_reg(back_chain, 8), p64_memory(isel, &chain, 0, 8));
	p64_emit3(isel, PPC_SUBF, p64_reg(PPC_R1, 8), p64_reg(total, 8), p64_reg(PPC_R1, 8));
	p64_emit2(isel, PPC_STORE, p64_memory(isel, &chain, 0, 8), p64_reg(back_chain, 8));

	/* The block starts above the outgoing arguments of the frame, where the text output adds their size. */
	p64_emit1(isel, PPC_ALLOCA_ADDR, p64_reg(result, 8));
	if (align > 16) {
		p64_add_immediate(isel, result, result, (int64_t)(align - 1));
		bits = 0;
		while (((unsigned)1 << bits) < align)
			bits++;

		p64_emit4(isel, PPC_RLDICR, p64_reg(result, 8), p64_reg(result, 8), p64_imm(0), p64_imm(63 - (int64_t)bits));
	}

	/* The frame is addressed from r31 because r1 moves. */
	isel->out->needs_frame_pointer = 1;
	isel->has_alloca = 1;
}

/* Lowers the save of the stack position: r1 as it is. */
static void
p64_lower_stacksave(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;

	/* The position is r1 itself. */
	result = isel->vreg_map[inst->result];
	p64_emit2(isel, PPC_MR, p64_reg(result, 8), p64_reg(PPC_R1, 8));
	isel->out->needs_frame_pointer = 1;
	isel->has_alloca = 1;
}

/* Lowers the restore of a stack position: r1 is set back to it, which frees the blocks allocated since. */
static void
p64_lower_stackrestore(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg position;

	/* The back chain at the old position is still there. */
	position = p64_value(isel, &inst->a[0], IR_I64);
	p64_emit2(isel, PPC_MR, p64_reg(PPC_R1, 8), p64_reg(position, 8));
	isel->out->needs_frame_pointer = 1;
	isel->has_alloca = 1;
}

/* Lowers va_start: the va_list is one pointer, to the first unnamed argument in the parameter save area. */
static void
p64_lower_vastart(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct p64_state *state;
	struct p64_place list;
	cg_reg pointer;
	int32_t slot;

	state = p64_state(isel);

	/* The address of the first unnamed argument is in the area, which the entry filled. */
	pointer = p64_new_gpr(isel);
	slot = p64_entry_args_slot(isel);
	p64_emit2(isel, PPC_ADDI, p64_reg(pointer, 8), cg_opd_slot((uint32_t)slot, (int64_t)state->first_variable_doubleword * 8, 8));

	/* Writes it to the va_list. */
	list = p64_place_of_operand(isel, &inst->a[0], 0);
	p64_emit2(isel, PPC_STORE, p64_memory(isel, &list, 0, 8), p64_reg(pointer, 8));
}

/* Lowers va_arg: the value is read at the pointer, which moves on by the doublewords the value takes. */
static void
p64_lower_vaarg(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct p64_place list;
	struct p64_place source;
	struct p64_place dest;
	const struct ir_agg *agg;
	cg_reg pointer;
	cg_reg advanced;
	cg_reg result;
	cg_reg temporary;
	uint64_t size;
	uint64_t element_size;
	unsigned element;
	unsigned bytes;
	unsigned align;
	int homogeneous;

	list = p64_place_of_operand(isel, &inst->a[0], 0);
	pointer = p64_new_gpr(isel);
	p64_emit2(isel, PPC_LOAD, p64_reg(pointer, 8), p64_memory(isel, &list, 0, 8));

	/* A scalar sits in one doubleword; a value smaller than it is at the high end. */
	if (inst->type != IR_BLK) {
		bytes = ir_type_size(inst->type);
		result = isel->vreg_map[inst->result];
		source = p64_place_of_register(pointer, (int64_t)(8 - bytes));
		if (inst->type == IR_I64) {
			p64_emit2(isel, PPC_LOAD, p64_reg(result, 8), p64_memory(isel, &source, 0, 8));
		} else if (ir_type_is_int(inst->type)) {
			p64_emit2(isel, PPC_LOAD, p64_reg(result, 4), p64_memory(isel, &source, 0, bytes));
		} else if (inst->type == IR_F64) {
			source = p64_place_of_register(pointer, 0);
			p64_load_fpr(isel, result, &source, 0, 8, 8);
		} else {
			/* A float is passed as a double, so a double is read and rounded. */
			source = p64_place_of_register(pointer, 0);
			temporary = p64_new_fpr(isel);
			p64_load_fpr(isel, temporary, &source, 0, 8, 8);
			p64_emit2(isel, PPC_FRSP, p64_reg(result, 4), p64_reg(temporary, 8));
		}

		advanced = p64_new_gpr(isel);
		p64_emit3(isel, PPC_ADDI, p64_reg(advanced, 8), p64_reg(pointer, 8), p64_imm(8));
		p64_emit2(isel, PPC_STORE, p64_memory(isel, &list, 0, 8), p64_reg(advanced, 8));
		return;
	}

	/* An aggregate is copied from the doublewords it takes. */
	agg = inst->agg;
	size = agg->size;
	homogeneous = p64_hfa(agg, NULL, NULL);

	/* A complex value is two scalars, one doubleword each, at the high end of it. */
	if ((agg->flags & IR_AGG_COMPLEX) != 0) {
		element_size = size / 2;
		for (element = 0;
		     element < 2;
		     element++) {
			source = p64_place_of_register(pointer, (int64_t)(element * 8 + (8 - element_size)));
			dest = p64_place_of_operand(isel, &inst->a[1], (int64_t)(element * element_size));
			p64_copy(isel, &dest, &source, element_size, (unsigned)element_size);
		}

		advanced = p64_new_gpr(isel);
		p64_emit3(isel, PPC_ADDI, p64_reg(advanced, 8), p64_reg(pointer, 8), p64_imm(16));
		p64_emit2(isel, PPC_STORE, p64_memory(isel, &list, 0, 8), p64_reg(advanced, 8));
		return;
	}

	/* An aggregate aligned to 16 bytes starts on an even doubleword. */
	if (!homogeneous && agg->abi_align >= 16) {
		advanced = p64_new_gpr(isel);
		p64_add_immediate(isel, advanced, pointer, 15);
		pointer = p64_new_gpr(isel);
		p64_emit4(isel, PPC_RLDICR, p64_reg(pointer, 8), p64_reg(advanced, 8), p64_imm(0), p64_imm(59));
	}

	/* A value smaller than a doubleword is at the high end of it. */
	source = p64_place_of_register(pointer, 0);
	if (size < 8)
		source.disp = (int64_t)(8 - size);

	dest = p64_place_of_operand(isel, &inst->a[1], 0);
	align = agg->align;
	if (align > 8)
		align = 8;

	if (align == 0)
		align = 1;

	if (size > 0)
		p64_copy(isel, &dest, &source, size, align);

	advanced = p64_new_gpr(isel);
	p64_add_immediate(isel, advanced, pointer, (int64_t)((size + 7) / 8 * 8));
	p64_emit2(isel, PPC_STORE, p64_memory(isel, &list, 0, 8), p64_reg(advanced, 8));
}

/* Lowers va_copy: the va_list is one pointer. */
static void
p64_lower_vacopy(
	struct ppc_isel *isel,
	const struct ir_inst *inst)
{
	struct p64_place dest;
	struct p64_place source;
	cg_reg pointer;

	/* Reads the pointer of the source list and writes it to the destination list. */
	dest = p64_place_of_operand(isel, &inst->a[0], 0);
	source = p64_place_of_operand(isel, &inst->a[1], 0);
	pointer = p64_new_gpr(isel);
	p64_emit2(isel, PPC_LOAD, p64_reg(pointer, 8), p64_memory(isel, &source, 0, 8));
	p64_emit2(isel, PPC_STORE, p64_memory(isel, &dest, 0, 8), p64_reg(pointer, 8));
}

/*
 * Reads the allocated function to find what its frame must hold.
 *
 * It finds the registers to save (the callee-saved ones the allocation used, the ones
 * an instruction names, r31 when r1 moves, and f31 when the function spills
 * since f31 is a spill scratch register), whether the function calls, how
 * large a parameter save area its calls need, and whether it has any slot.
 *
 * A call that has arguments reserves at least the eight doublewords the
 * registers are the home of, and its packed operand carries the size the
 * layout gave from bit 8 up.
 */
static void
p64_frame_scan(
	const struct cg_func *func,
	struct p64_frame *frame,
	uint64_t *area_need,
	int *has_slots)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	const struct cg_slot *slot;
	uint64_t named;
	uint64_t mask;
	uint64_t packed;
	uint64_t save_area;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t slot_number;
	unsigned position;
	unsigned reg;
	int alloca_seen;

	/* Looks at every instruction: calls and the registers it names. */
	named = 0;
	save_area = 0;
	alloca_seen = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);

			/* A call: its parameter save area is the size in its packed operand, and eight doublewords at least when it has arguments. */
			if (inst->opcode == PPC_BL || inst->opcode == PPC_BCTRL) {
				if (inst->opcode == PPC_BL)
					packed = (uint64_t)inst->op[1].u.imm;
				else
					packed = (uint64_t)inst->op[0].u.imm;

				frame->has_calls = 1;
				if ((packed & 0xFFU) != 0 && (packed >> 8) < 64)
					packed = ((packed & 0xFFU) | ((uint64_t)64 << 8));

				if ((packed >> 8) > save_area)
					save_area = packed >> 8;
			}

			if (inst->opcode == PPC_ALLOCA_ADDR)
				alloca_seen = 1;

			/* A register an instruction names is in use even when the allocation did not record it. */
			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				if (inst->op[position].kind == CG_OPD_REG) {
					p64_frame_note_register(&named, inst->op[position].u.reg);
				} else if (inst->op[position].kind == CG_OPD_MEM) {
					p64_frame_note_register(&named, inst->op[position].u.mem.base);
					p64_frame_note_register(&named, inst->op[position].u.mem.index);
				}
			}
		}
	}

	/* The function's own flag for a call, which the lowering sets. */
	if (func->has_calls)
		frame->has_calls = 1;

	/* Whether there is any slot with a place in the frame, and a spill slot, which means f31 is used. */
	*has_slots = 0;
	mask = func->used_callee_saved | named;
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		slot = cg_slot_at(func, slot_number);
		if (slot->size != 0)
			*has_slots = 1;

		if (slot->is_spill)
			mask |= (uint64_t)1 << PPC_F31;
	}

	/* r1 moves in a function with a dynamic allocation, so r31 keeps the frame base. */
	if (func->needs_frame_pointer || alloca_seen) {
		frame->uses_frame_pointer = 1;
		mask |= (uint64_t)1 << PPC_R31;
	}

	/* Only the callee-saved registers are saved, general ones first. */
	mask &= PPC_GPR_CALLEE_SAVED | PPC_FPR_CALLEE_SAVED;
	frame->saved_count = 0;
	for (reg = PPC_R14;
	     reg <= PPC_F31;
	     reg++) {
		if (reg > PPC_R31 && reg < PPC_F14)
			continue;

		if ((mask & ((uint64_t)1 << reg)) != 0) {
			frame->saved[frame->saved_count] = reg;
			frame->saved_count++;
		}
	}

	*area_need = save_area;
}

/* Marks a register in a mask of the registers 0 to 63, when it is one of them. */
static void
p64_frame_note_register(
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
p64_displacement_high(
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
p64_displacement_fits(
	int64_t displacement)
{
	/* The field holds -32768 to 32767. */
	if (displacement < P64_DISP_MIN)
		return 0;

	if (displacement > P64_DISP_MAX)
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
p64_frame_put(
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
p64_frame_put_save(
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

	/* The place and the register. */
	memory = cg_opd_mem(base, CG_REG_NONE, 1, disp, 8);
	value = cg_opd_reg(reg, 8);

	/* A floating-point register is moved with the floating-point instructions. */
	if (reg >= PPC_F0 && reg <= PPC_F31) {
		if (is_load)
			opcode = PPC_LFD;
		else
			opcode = PPC_STFD;
	} else {
		if (is_load)
			opcode = PPC_LOAD;
		else
			opcode = PPC_STORE;
	}

	/* A load names the register first and a store the place. */
	if (is_load)
		next = p64_frame_put(block, position, opcode, value, memory, cg_opd_none());
	else
		next = p64_frame_put(block, position, opcode, memory, value, cg_opd_none());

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
 * Values referenced: [ELFV2] 2.3.3.1 "Prologue and Epilogue" (mflr r0, std r0 16(r1), stdu r1 -N(r1)).
 */
static void
p64_frame_insert_prologue(
	struct cg_func *func,
	const struct p64_frame *frame)
{
	struct cg_block *block;
	struct cg_operand r0;
	struct cg_operand r1;
	struct cg_operand r11;
	struct cg_operand r12;
	uint32_t position;
	unsigned number;

	block = cg_block_at(func, 0);
	r0 = cg_opd_reg(PPC_R0, 8);
	r1 = cg_opd_reg(PPC_R1, 8);
	r11 = cg_opd_reg(PPC_R11, 8);
	r12 = cg_opd_reg(PPC_R12, 8);
	position = 0;

	/* Saves the return address where the function's caller keeps room for it. */
	if (frame->has_calls) {
		position = p64_frame_put(block, position, PPC_MFLR, r0, cg_opd_none(), cg_opd_none());
		position = p64_frame_put(block, position, PPC_STORE, cg_opd_mem(PPC_R1, CG_REG_NONE, 1, P64_LR_SAVE_OFFSET, 8), r0, cg_opd_none());
	}

	/* Takes the frame, with the old r1 written at the new one as the back chain. */
	if (frame->size != 0 && frame->size <= P64_FRAME_SMALL) {
		position = p64_frame_put(block, position, PPC_STU, cg_opd_mem(PPC_R1, CG_REG_NONE, 1, -(int64_t)frame->size, 8), r1, cg_opd_none());
	} else if (frame->size != 0) {
		/* The size is built in r11 from its two halves and subtracted from r1. */
		position = p64_frame_put(block, position, PPC_MR, r12, r1, cg_opd_none());
		position = p64_frame_put(block, position, PPC_LIS, r11, cg_opd_imm((int64_t)(frame->size >> 16), 8), cg_opd_none());
		position = p64_frame_put(block, position, PPC_ORI, r11, r11, cg_opd_imm((int64_t)(frame->size & 0xFFFFU), 8));
		position = p64_frame_put(block, position, PPC_SUBF, r1, r11, r1);
		position = p64_frame_put(block, position, PPC_STORE, cg_opd_mem(PPC_R1, CG_REG_NONE, 1, 0, 8), r12, cg_opd_none());
	}

	/* Saves the callee-saved registers the function uses, above the outgoing area. */
	for (number = 0;
	     number < frame->saved_count;
	     number++)
		position = p64_frame_put_save(block, position, frame->saved[number], PPC_R1, (int64_t)(frame->outgoing + (uint64_t)number * 8), 0);

	/* The frame base register takes r1 once r1 has its final value. */
	if (frame->uses_frame_pointer)
		position = p64_frame_put(block, position, PPC_MR, cg_opd_reg(PPC_R31, 8), r1, cg_opd_none());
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
p64_frame_insert_epilogue(
	struct cg_block *block,
	uint32_t position,
	const struct p64_frame *frame)
{
	struct cg_operand r0;
	struct cg_operand r1;
	cg_reg base;
	unsigned number;
	unsigned frame_register_number;
	int has_frame_register;

	r0 = cg_opd_reg(PPC_R0, 8);
	r1 = cg_opd_reg(PPC_R1, 8);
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

		position = p64_frame_put_save(block, position, frame->saved[number], base, (int64_t)(frame->outgoing + (uint64_t)number * 8), 1);
	}

	/*
	 * Gives the frame back: r1 is the frame base plus the size, from r31 when r1 moved.  The back chain
	 * is not read, since a dynamic allocation may have left it overwritten (the new outgoing area and the
	 * block reach into the header of the frame they were taken from).
	 */
	if (frame->size != 0)
		position = p64_frame_put(block, position, PPC_ADDI, r1, cg_opd_mem(base, CG_REG_NONE, 1, (int64_t)frame->size, 8), cg_opd_none());

	/* r31 comes back last: it is the base of the load, which has gone with r1. */
	if (has_frame_register)
		position = p64_frame_put_save(block, position, PPC_R31, PPC_R31, (int64_t)(frame->outgoing + (uint64_t)frame_register_number * 8), 1);

	/* The return address is in the caller's frame, which r1 now points at. */
	if (frame->has_calls) {
		position = p64_frame_put(block, position, PPC_LOAD, r0, cg_opd_mem(PPC_R1, CG_REG_NONE, 1, P64_LR_SAVE_OFFSET, 8), cg_opd_none());
		position = p64_frame_put(block, position, PPC_MTLR, r0, cg_opd_none(), cg_opd_none());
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
p64_frame_fix_displacements(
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
	unsigned size;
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

			/* The load of the offset of a thread-local symbol or of the address of a symbol from the table names the symbol, and the assembler writes the low half of the symbol's word of the table as its displacement. */
			mem = &inst->op[position].u.mem;
			if (inst->op[position].kind == CG_OPD_MEM && mem->symbol != 0 && (mem->ref == CG_REF_TLS_IE || mem->ref == CG_REF_GOT)) {
				inst_number++;
				continue;
			}

			/* Every slot has been named by a register by now. */
			if (inst->op[position].kind != CG_OPD_MEM || mem->slot >= 0 || mem->symbol != 0)
				zc_internal_error(__FILE__, __LINE__, "memory operand that is not resolved");

			displacement = mem->disp;
			size = inst->op[position].size;

			/* A doubleword access has a displacement that is a multiple of 4: the instruction has no room for the low bits. */
			if ((inst->opcode == PPC_LOAD || inst->opcode == PPC_STORE || inst->opcode == PPC_STU) && size == 8 && (displacement & 3) != 0)
				zc_internal_error(__FILE__, __LINE__, "doubleword access at a displacement that is not a multiple of 4");

			/* A displacement that fits needs no change, except that an address of memory becomes a plain add. */
			if (p64_displacement_fits(displacement)) {
				if (inst->opcode == PPC_ADDI) {
					base = mem->base;
					inst->operand_count = 3;
					inst->op[1] = cg_opd_reg(base, 8);
					inst->op[2] = cg_opd_imm(displacement, 8);
				}

				inst_number++;
				continue;
			}

			/* A displacement of more than 32 bits is a frame too large. */
			high = p64_displacement_high(displacement);
			low = displacement - high * 65536;
			if (high < -32768 || high > 32767)
				zc_internal_error(__FILE__, __LINE__, "displacement too large");

			base = mem->base;

			/* An address of memory is the base plus the high half, plus the low half. */
			if (inst->opcode == PPC_ADDI) {
				temporary = inst->op[0].u.reg;
				inst->opcode = PPC_ADDIS;
				inst->operand_count = 3;
				inst->op[1] = cg_opd_reg(base, 8);
				inst->op[2] = cg_opd_imm(high, 8);
				added = cg_insert(block, inst_number + 1, PPC_ADDI, 3, NULL);
				added->op[0] = cg_opd_reg(temporary, 8);
				added->op[1] = cg_opd_reg(temporary, 8);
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
			added->op[0] = cg_opd_reg(temporary, 8);
			added->op[1] = cg_opd_reg(base, 8);
			added->op[2] = cg_opd_imm(high, 8);
			inst_number += 2;
		}
	}
}
