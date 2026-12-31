/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for riscv64: IR into MIR over virtual registers.
 *
 * A 32-bit value is kept sign-extended in its register (the canonical form
 * the psABI uses), narrower ones are kept sign-extended from their own width
 * too, so that the signed and the unsigned order of the 64-bit register are
 * the order of the narrow type and every comparison reads the whole register.
 * Operations of a narrow type run on the whole register and are put back into
 * the canonical form afterwards.  A comparison followed by the branch on it
 * becomes one conditional branch.  Addresses are position independent: auipc
 * with %pcrel_hi and %pcrel_lo for a symbol bound in the module, a GOT load
 * for any other, and every call goes through the PLT form.
 *
 * Every MIR block of a function is a straight run ending in terminators.
 * Block 0 is the entry, which copies the parameters out of their ABI
 * locations and jumps to the MIR block of IR block 0; IR block i is MIR
 * block i + 1, and the blocks a lowering needs on the way (switch) follow
 * them.  Operands are written destination first; a register operand is
 * always the full register, and the size of a memory operand is the width of
 * the access.
 *
 * A variadic function saves a0 to a7 in a register save area whose slot has
 * size zero and the alignment RV_SAVE_MARK_ALIGN: the frame layout puts it
 * just below s0, so that the saved registers and the arguments the caller
 * left on the stack form one run that va_arg walks.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "riscv64/rv.h"

/* A copy or fill of at most this many bytes is written out inline; a larger one calls memcpy or memset. */
#define RV_INLINE_BLOCK_LIMIT		128U

/* The alignment that marks the slot of the variadic register save area (the layout of the frame puts that slot at s0 - 64). */
#define RV_SAVE_MARK_ALIGN		64U

/* The size of a va_list object: a pointer. */
#define RV_VA_LIST_SIZE			8U

/* A byte repeated into all eight bytes of a register, which times a byte value fills memory with it. */
#define RV_BYTE_ONES			(((uint64_t)0x01010101UL << 32) | (uint64_t)0x01010101UL)

/* The most values a jump table may cover. */
#define RV_JUMP_TABLE_LIMIT		65536U

/* The range of a 12-bit signed immediate. */
#define RV_IMM12_MIN			(-2048)
#define RV_IMM12_MAX			2047

/*
 * The integer and floating argument registers: a0 to a7 and fa0 to fa7.
 *
 * Values referenced: [RVPSABI] v1.0, "Register Convention" (a0-a7 are x10-x17, fa0-fa7 are
 * f10-f17).
 */
static const cg_reg rv_gp_argument_registers[8] = {
	RV_X10, RV_X11, RV_X12, RV_X13, RV_X14, RV_X15, RV_X16, RV_X17
};

/* The floating argument registers (see rv_gp_argument_registers). */
static const cg_reg rv_fp_argument_registers[8] = {
	RV_F10, RV_F11, RV_F12, RV_F13, RV_F14, RV_F15, RV_F16, RV_F17
};

/*
 * The caller-saved registers a call destroys, CG_REG_NONE-terminated: ra,
 * t0 to t2, a0 to a7, t3 to t6, ft0 to ft7, fa0 to fa7 and ft8 to ft11.
 *
 * Values referenced: [RVPSABI] v1.0, "Register Convention" Table 1 and Table 2 (which registers
 * a call preserves: s0 to s11, fs0 to fs11 and sp; every other one is caller-saved).
 */
static const cg_reg rv_call_clobbers[] = {
	RV_X1, RV_X5, RV_X6, RV_X7,
	RV_X10, RV_X11, RV_X12, RV_X13, RV_X14, RV_X15, RV_X16, RV_X17,
	RV_X28, RV_X29, RV_X30, RV_X31,
	RV_F0, RV_F1, RV_F2, RV_F3, RV_F4, RV_F5, RV_F6, RV_F7,
	RV_F10, RV_F11, RV_F12, RV_F13, RV_F14, RV_F15, RV_F16, RV_F17,
	RV_F28, RV_F29, RV_F30, RV_F31,
	CG_REG_NONE
};

/*
 * The registers a call may write as results: a0, a1, fa0, fa1.
 *
 * Values referenced: [RVPSABI] v1.0, "Integer Calling Convention" and "Hardware Floating-point
 * Calling Convention" (results come back in a0, a1, fa0, fa1).
 */
static const cg_reg rv_call_results[] = {
	RV_X10, RV_X11, RV_F10, RV_F11, CG_REG_NONE
};

/*
 * The implicit uses of a call, by the count of a registers (0..8) and of fa
 * registers (0..8) its arguments use, each CG_REG_NONE-terminated.  Filled once
 * by rv_init_call_tables; an empty list until then.
 */
static cg_reg rv_call_uses[9][9][18];

/*
 * The implicit uses of a return, by the mask of a0 (1), a1 (2), fa0 (4) and
 * fa1 (8), each terminated.  Filled once by rv_init_call_tables.
 */
static cg_reg rv_return_uses[16][5];

/*
 * Whether rv_init_call_tables has filled the two tables above: 0 until the
 * first call of rv_lower_function or rv_operand_info, which fill them for
 * the rest of the run.  The tables depend on nothing else, so the result is
 * the same whoever fills them first.
 */
static int rv_call_tables_ready;

/*
 * The integer registers allocation may use, in preference order: the
 * caller-saved ones first so that a leaf function saves nothing.  zero, ra, sp,
 * gp, tp and s0 are fixed; t4 is the temporary of the frame code and t5 and t6
 * are the spill scratch registers.
 */
static const cg_reg rv_gpr_allocatable[] = {
	RV_X5, RV_X6, RV_X7, RV_X28,
	RV_X10, RV_X11, RV_X12, RV_X13, RV_X14, RV_X15, RV_X16, RV_X17,
	RV_X9, RV_X18, RV_X19, RV_X20, RV_X21, RV_X22, RV_X23, RV_X24, RV_X25, RV_X26, RV_X27,
	CG_REG_NONE
};

/* The two integer registers reserved for spill reloads (t5, t6). */
static const cg_reg rv_gpr_scratch[] = {
	RV_X30, RV_X31, CG_REG_NONE
};

/* The floating registers allocation may use, in preference order. */
static const cg_reg rv_fpr_allocatable[] = {
	RV_F0, RV_F1, RV_F2, RV_F3, RV_F4, RV_F5, RV_F6, RV_F7,
	RV_F10, RV_F11, RV_F12, RV_F13, RV_F14, RV_F15, RV_F16, RV_F17,
	RV_F28, RV_F29,
	RV_F8, RV_F9, RV_F18, RV_F19, RV_F20, RV_F21, RV_F22, RV_F23, RV_F24, RV_F25, RV_F26, RV_F27,
	CG_REG_NONE
};

/* The two floating registers reserved for spill reloads (ft10, ft11). */
static const cg_reg rv_fpr_scratch[] = {
	RV_F30, RV_F31, CG_REG_NONE
};

/*
 * The register classes: integer registers and floating registers.  s1 to s11
 * and fs0 to fs11 survive a call (s0 is the frame pointer and is saved by the
 * prologue); a spilled floating value is stored whole, 8 bytes.
 *
 * Values referenced: [RVPSABI] v1.0, "Register Convention" Table 1 and Table 2 (s1 to s11 and
 * fs0 to fs11 are callee-saved).
 */
static const struct cg_reg_class rv_classes[2] = {
	{ "gpr", 8, rv_gpr_allocatable, rv_gpr_scratch,
	  ((uint64_t)1 << RV_X9) |
	  ((uint64_t)1 << RV_X18) | ((uint64_t)1 << RV_X19) | ((uint64_t)1 << RV_X20) |
	  ((uint64_t)1 << RV_X21) | ((uint64_t)1 << RV_X22) | ((uint64_t)1 << RV_X23) |
	  ((uint64_t)1 << RV_X24) | ((uint64_t)1 << RV_X25) | ((uint64_t)1 << RV_X26) |
	  ((uint64_t)1 << RV_X27) },
	{ "fpr", 8, rv_fpr_allocatable, rv_fpr_scratch,
	  ((uint64_t)1 << RV_F8) | ((uint64_t)1 << RV_F9) |
	  ((uint64_t)1 << RV_F18) | ((uint64_t)1 << RV_F19) | ((uint64_t)1 << RV_F20) |
	  ((uint64_t)1 << RV_F21) | ((uint64_t)1 << RV_F22) | ((uint64_t)1 << RV_F23) |
	  ((uint64_t)1 << RV_F24) | ((uint64_t)1 << RV_F25) | ((uint64_t)1 << RV_F26) |
	  ((uint64_t)1 << RV_F27) }
};

/*
 * IR integer comparison condition (enum ir_cond from IR_EQ) -> the branch
 * condition that tests it, and whether the two operands trade places.
 *
 * Values referenced: [RVISA] "Conditional Branches" (beq, bne, blt, bge, bltu, bgeu: the
 * other four conditions swap the operands).
 */
static const unsigned char rv_branch_condition[10] = {
	RV_CC_EQ, RV_CC_NE, RV_CC_LT, RV_CC_GE, RV_CC_LT, RV_CC_GE,
	RV_CC_LTU, RV_CC_GEU, RV_CC_LTU, RV_CC_GEU
};

/* Whether the branch for an IR comparison condition reads the operands in the other order (see rv_branch_condition). */
static const unsigned char rv_branch_swap[10] = {
	0, 0, 0, 1, 1, 0, 0, 1, 1, 0
};

/*
 * The code generator of riscv64.
 */
const struct cg_target_ops rv_cg_target_ops = {
	&zc_target_riscv64,
	2,
	rv_classes,
	rv_lower_function,
	rv_operand_info,
	rv_successors,
	rv_spill_code,
	rv_finish_frame,
	rv_emit_body,
	rv_register_name,
	rv_schedule,
	NULL
};

static void rv_count_uses(struct rv_isel *isel);
static void rv_map_registers(struct rv_isel *isel);
static void rv_lower_entry(struct rv_isel *isel);
static void rv_lower_block(struct rv_isel *isel, const struct ir_block *block);
static void rv_lower_inst(struct rv_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static void rv_lower_global_address(struct rv_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
static int rv_symbol_is_local(const struct ir_module *module, uint32_t symbol);
static void rv_lower_binary(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_division(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_shift(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_icmp(struct rv_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
static void rv_lower_int_conversion(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_load(struct rv_isel *isel, const struct ir_inst *inst);
static int rv_load_extend_fused(const struct rv_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static void rv_lower_load_extend(struct rv_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static void rv_lower_store(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_memcpy(struct rv_isel *isel, const struct ir_operand *dst, const struct ir_operand *src, uint64_t size, unsigned align);
static void rv_lower_memset(struct rv_isel *isel, const struct ir_operand *dst, const struct ir_operand *byte, uint64_t size, unsigned align);
static void rv_lower_alloca(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_call(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_return(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_branch(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_switch(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_vastart(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_vaarg(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_init_call_tables(void);
static void rv_lower_stacksave(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_stackrestore(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_tls_address(struct rv_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
static void rv_lower_atomic_load(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_atomic_store(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_atomic_rmw(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_cmpxchg(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_fence(struct rv_isel *isel, const struct ir_inst *inst);
static unsigned rv_atomic_ordering(enum ir_memory_order order);
static void rv_zero_extend_register(struct rv_isel *isel, cg_reg dest, cg_reg source, enum ir_type type);
static cg_reg rv_field_shift(struct rv_isel *isel, cg_reg address);
static void rv_lower_subword_rmw(struct rv_isel *isel, const struct ir_inst *inst);
static cg_reg rv_lower_subword_exchange(struct rv_isel *isel, const struct ir_inst *inst, cg_reg address, const struct cg_operand *expected_memory, cg_reg *expected);
static void rv_emit_fence_sets(struct rv_isel *isel, unsigned predecessor, unsigned successor, unsigned mode);
static void rv_lower_asm(struct rv_isel *isel, const struct ir_inst *inst);
static int rv_asm_choose_registers(struct rv_isel *isel, const struct ir_inst *inst, cg_reg *place);
static cg_reg rv_asm_clobber_register(const char *name);
static cg_reg rv_asm_first_free(const cg_reg *table, const unsigned char *taken);
static void rv_asm_add(cg_reg *list, cg_reg reg);
static int rv_asm_list_has(const cg_reg *list, cg_reg reg);

/* The helpers of this file that the design does not name. */
static void rv_note_use(unsigned *use_count, const struct ir_operand *operand);
static int64_t rv_sign_extend(uint64_t value, unsigned size);
static int rv_fits_imm12(int64_t value);
static uint32_t rv_new_block(struct rv_isel *isel);
static void rv_add_immediate(struct rv_isel *isel, cg_reg dest, cg_reg base, int64_t immediate);
static void rv_canonicalize_from(struct rv_isel *isel, cg_reg dest, cg_reg source, enum ir_type type);
static struct cg_operand rv_memory_at(const struct cg_operand *memory, int64_t extra, unsigned size);
static void rv_settle_memory(struct rv_isel *isel, struct cg_operand *memory, uint64_t size);
static cg_reg rv_memory_address(struct rv_isel *isel, const struct cg_operand *memory);
static uint32_t rv_load_opcode(unsigned size);
static uint32_t rv_store_opcode(unsigned size);
static void rv_fill_memory(struct rv_isel *isel, const struct cg_operand *dst, cg_reg pattern, uint64_t size, unsigned align);
static void rv_lower_constant(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_copy(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_unary(struct rv_isel *isel, const struct ir_inst *inst);
static void rv_lower_runtime_call(struct rv_isel *isel, const char *name, cg_reg first, cg_reg second, cg_reg third, enum ir_type second_type);
static void rv_place_stack_part(struct rv_isel *isel, const struct rv_call_request *request, unsigned number, const struct rv_arg_loc *loc, unsigned part_number, cg_reg pointer);
static void rv_place_register_part(struct rv_isel *isel, const struct rv_call_request *request, unsigned number, const struct rv_arg_loc *loc, unsigned part_number, cg_reg pointer);
static void rv_take_call_result(struct rv_isel *isel, const struct rv_call_request *request, const struct rv_call_layout *layout);
static void rv_load_part(struct rv_isel *isel, cg_reg dst, const struct rv_part *part, const struct cg_operand *object, unsigned align);
static void rv_store_part(struct rv_isel *isel, const struct cg_operand *object, const struct rv_part *part, cg_reg src, unsigned align);
static unsigned rv_offset_align(unsigned align, uint64_t offset);
static uint32_t rv_load_zero_opcode(unsigned size);
static uint32_t rv_return_mask(const struct rv_arg_loc *loc);
static void rv_lower_switch_table(struct rv_isel *isel, const struct ir_inst *inst, cg_reg value);
static void rv_lower_switch_chain(struct rv_isel *isel, const struct ir_inst *inst, cg_reg value);
static uint64_t rv_named_stack_end(const struct rv_isel *isel);
static void rv_receive_register_scalar(struct rv_isel *isel, const struct ir_param *param, const struct rv_part *part);
static void rv_receive_stack_scalar(struct rv_isel *isel, const struct ir_param *param, uint64_t offset);
static unsigned rv_piece_size(uint64_t remaining, unsigned align);

/*
 * Lowers one IR function into MIR with virtual registers: the calling convention, then each instruction: 0, or -1 after a diagnostic.
 */
int
rv_lower_function(
	struct cg_func *out,
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
{
	struct rv_isel isel;
	unsigned long errors_before;
	uint32_t block_count;
	uint32_t block_number;

	/* Fills the implicit-use tables that the descriptions of calls and returns read. */
	rv_init_call_tables();

	/* Starts the state of this function with the output, the module and no maps yet. */
	memset(&isel, 0, sizeof(isel));
	isel.out = out;
	isel.module = module;
	isel.func = func;
	isel.diag = diag;
	isel.arena = out->arena;
	isel.hidden_result = CG_REG_NONE;
	isel.save_mark_slot = -1;
	errors_before = diag->error_count;

	/* Counts the uses of each register, then gives every register and slot its machine form. */
	rv_count_uses(&isel);
	rv_map_registers(&isel);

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
	rv_lower_entry(&isel);

	/* Lowers each IR block into its machine block. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		rv_lower_block(&isel, ir_block_at(func, block_number));

	/* Reports a function that had a form this lowering cannot do. */
	if (diag->error_count != errors_before)
		return -1;

	/* Succeeded: the function is in machine form with virtual registers. */
	return 0;
}

/*
 * Reports the uses, definitions, fixed registers, clobbers and terminator, call and copy flags of one MIR instruction.
 */
void
rv_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	unsigned position;
	uint64_t packed;
	unsigned general_count;
	unsigned float_count;
	unsigned mask;

	/* Fills the implicit-use tables first, so that a call described before any lowering is complete. */
	rv_init_call_tables();

	/* Starts from an instruction that reads nothing, writes nothing and fixes nothing. */
	memset(info, 0, sizeof(*info));
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++)
		info->tied[position] = -1;

	/* Describes the instruction by its opcode. */
	switch (inst->opcode) {
	case RV_MV:
	case RV_FMV_S:
	case RV_FMV_D:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;

		/* A move between two registers is a copy that may be dropped when both sides share a register. */
		if (inst->op[0].kind == CG_OPD_REG && inst->op[1].kind == CG_OPD_REG)
			info->is_copy = 1;
		break;

	case RV_LI:
	case RV_LUI:
	case RV_LA:
	case RV_SLOTADDR:
	case RV_ALLOCA_ADDR:
	case RV_SP_SAVE:
	case RV_TLS_LE:
	case RV_TLS_IE:
		info->flags[0] = CG_DEF;
		break;

	case RV_ADDI:
	case RV_ADDIW:
	case RV_ANDI:
	case RV_ORI:
	case RV_XORI:
	case RV_SLTI:
	case RV_SLTIU:
	case RV_SLLI:
	case RV_SLLIW:
	case RV_SRLI:
	case RV_SRLIW:
	case RV_SRAI:
	case RV_SRAIW:
	case RV_FNEG_S:
	case RV_FNEG_D:
	case RV_FCVT_S_D:
	case RV_FCVT_D_S:
	case RV_FCVT_W_S:
	case RV_FCVT_WU_S:
	case RV_FCVT_L_S:
	case RV_FCVT_LU_S:
	case RV_FCVT_W_D:
	case RV_FCVT_WU_D:
	case RV_FCVT_L_D:
	case RV_FCVT_LU_D:
	case RV_FCVT_S_W:
	case RV_FCVT_S_WU:
	case RV_FCVT_S_L:
	case RV_FCVT_S_LU:
	case RV_FCVT_D_W:
	case RV_FCVT_D_WU:
	case RV_FCVT_D_L:
	case RV_FCVT_D_LU:
	case RV_FMV_X_W:
	case RV_FMV_X_D:
	case RV_FMV_W_X:
	case RV_FMV_D_X:
	case RV_LR:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		break;

	case RV_ADD:
	case RV_ADDW:
	case RV_SUB:
	case RV_SUBW:
	case RV_AND:
	case RV_OR:
	case RV_XOR:
	case RV_SLL:
	case RV_SLLW:
	case RV_SRL:
	case RV_SRLW:
	case RV_SRA:
	case RV_SRAW:
	case RV_SLT:
	case RV_SLTU:
	case RV_MUL:
	case RV_MULW:
	case RV_MULHU:
	case RV_MULH:
	case RV_DIV:
	case RV_DIVU:
	case RV_DIVW:
	case RV_DIVUW:
	case RV_REM:
	case RV_REMU:
	case RV_REMW:
	case RV_REMUW:
	case RV_FADD_S:
	case RV_FADD_D:
	case RV_FSUB_S:
	case RV_FSUB_D:
	case RV_FMUL_S:
	case RV_FMUL_D:
	case RV_FDIV_S:
	case RV_FDIV_D:
	case RV_FEQ_S:
	case RV_FEQ_D:
	case RV_FLT_S:
	case RV_FLT_D:
	case RV_FLE_S:
	case RV_FLE_D:
	case RV_SC:
	case RV_AMO:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		info->flags[2] = CG_USE;
		break;

	case RV_LB:
	case RV_LH:
	case RV_LW:
	case RV_LD:
	case RV_LBU:
	case RV_LHU:
	case RV_LWU:
	case RV_FLW:
	case RV_FLD:
		/* The base register of the memory operand is read by every access. */
		info->flags[0] = CG_DEF;
		break;

	case RV_SB:
	case RV_SH:
	case RV_SW:
	case RV_SD:
	case RV_FSW:
	case RV_FSD:
		info->flags[1] = CG_USE;
		break;

	case RV_BCC:
		info->flags[1] = CG_USE;
		info->flags[2] = CG_USE;
		info->is_terminator = 1;
		break;

	case RV_J:
	case RV_JT_TARGET:
		info->is_terminator = 1;
		break;

	case RV_JMP_TABLE:
		/* The index is read and is dead afterwards, so the jump sequence may use its register; the table address is built in t4, which allocation never hands out. */
		info->flags[0] = CG_USE;
		info->is_terminator = 1;
		break;

	case RV_RET:
		/* The result registers named by the mask are read by the return. */
		mask = (unsigned)inst->op[0].u.imm & 15U;
		info->implicit_uses = rv_return_uses[mask];
		info->is_terminator = 1;
		break;

	case RV_CALL:
	case RV_CALLR:
		/* The packed operand says which argument registers the call reads. */
		if (inst->opcode == RV_CALLR)
			info->flags[0] = CG_USE;

		packed = (uint64_t)inst->op[1].u.imm;
		general_count = (unsigned)(packed & 15U);
		float_count = (unsigned)((packed >> 4) & 15U);
		if (general_count > 8)
			zc_internal_error(__FILE__, __LINE__, "call with more than eight integer argument registers");
		if (float_count > 8)
			zc_internal_error(__FILE__, __LINE__, "call with more than eight floating argument registers");
		info->clobbers = rv_call_clobbers;
		info->implicit_uses = rv_call_uses[general_count][float_count];
		info->implicit_defs = rv_call_results;
		info->is_call = 1;
		break;

	case RV_SUB_SP:
	case RV_SP_RESTORE:
		info->flags[0] = CG_USE;
		break;

	case RV_FENCE:
	case RV_TRAP:
		/* No register is named. */
		break;

	case RV_CAS:
		/* The old value is written before the other operands are read. */
		info->flags[0] = CG_EARLY_DEF;
		info->flags[1] = CG_USE;
		info->flags[2] = CG_USE;
		info->flags[3] = CG_USE;
		break;

	case RV_ATOMIC_SUBWORD:
		/*
		 * The three registers are fixed to t0, t1 and t2, and the expansion reads and writes all of them.
		 * Four operands are a read-modify-write: the immediate holds the operation (add or swap, at the position of the funct5 field of an AMO) and the ordering bits.
		 * Three operands are a compare and exchange, always with the strongest ordering; t0 holds the expected value on entry.
		 */
		if (inst->operand_count != 3 && inst->operand_count != 4)
			zc_internal_error(__FILE__, __LINE__, "sub-word atomic with a wrong number of operands");

		info->flags[0] = CG_USE | CG_DEF;
		if (inst->operand_count == 4)
			info->flags[0] = CG_DEF;

		info->flags[1] = CG_USE | CG_DEF;
		info->flags[2] = CG_USE | CG_DEF;
		info->fixed[0] = RV_X5;
		info->fixed[1] = RV_X6;
		info->fixed[2] = RV_X7;
		break;

	case RV_TLS_GD:
		/* The general-dynamic sequence calls the thread-local address function. */
		info->clobbers = rv_call_clobbers;
		info->implicit_defs = rv_call_results;
		info->is_call = 1;
		break;

	case RV_ASM:
		/* An inline assembly statement reads, writes and destroys the registers its description lists, as a call does. */
		if (inst->inline_asm == NULL)
			zc_internal_error(__FILE__, __LINE__, "asm instruction without its description");

		info->implicit_uses = inst->inline_asm->uses;
		info->implicit_defs = inst->inline_asm->defs;
		info->clobbers = inst->inline_asm->clobbers;
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "unknown MIR opcode");
		break;
	}

	/* The zero register is a constant: reading it makes nothing live. */
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		if (inst->op[position].kind == CG_OPD_REG && inst->op[position].u.reg == RV_ZERO)
			info->flags[position] = 0;
	}
}

/*
 * Appends the blocks one terminator can reach.
 */
void
rv_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	uint32_t *slot;

	/* A conditional branch reaches its target; the jump after it reaches the other. */
	if (terminator->opcode == RV_BCC) {
		slot = zc_vec_push(succs);
		*slot = terminator->op[3].u.block;
		return;
	}

	/* A jump and a jump-table entry reach their target. */
	if (terminator->opcode == RV_J || terminator->opcode == RV_JT_TARGET) {
		slot = zc_vec_push(succs);
		*slot = terminator->op[0].u.block;
		return;
	}

	/* The jump that reads the table index and the return reach nothing themselves: the entries after the jump name the targets. */
	if (terminator->opcode == RV_JMP_TABLE || terminator->opcode == RV_RET)
		return;

	/* Any other instruction is not a terminator. */
	zc_internal_error(__FILE__, __LINE__, "successors of an instruction that is not a terminator");
}

/* Adds one operand's register to the use counts. */
static void
rv_note_use(
	unsigned *use_count,
	const struct ir_operand *operand)
{
	/* Only a register operand is a use of a register. */
	if (operand->kind == IR_OPD_VREG)
		use_count[operand->u.vreg]++;
}

/* Counts the uses of every IR register of the function and finds the slot addresses that fold into a load or store. */
static void
rv_count_uses(
	struct rv_isel *isel)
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

	func = isel->func;
	register_total = (size_t)func->vreg_count + 1;

	/* Makes the tables indexed by IR register. */
	isel->use_count = zc_arena_alloc(isel->arena, register_total * sizeof(unsigned), sizeof(unsigned));
	isel->folded_address = zc_arena_alloc(isel->arena, register_total * sizeof(const struct ir_inst *), sizeof(const struct ir_inst *));
	definition_count = zc_arena_alloc(isel->arena, register_total * sizeof(unsigned), sizeof(unsigned));
	isel->def_count = definition_count;
	definition = zc_arena_alloc(isel->arena, register_total * sizeof(const struct ir_inst *), sizeof(const struct ir_inst *));
	definition_block = zc_arena_alloc(isel->arena, register_total * sizeof(uint32_t), sizeof(uint32_t));
	memset(isel->use_count, 0, register_total * sizeof(unsigned));
	memset(isel->folded_address, 0, register_total * sizeof(const struct ir_inst *));
	memset(definition_count, 0, register_total * sizeof(unsigned));
	memset(definition, 0, register_total * sizeof(const struct ir_inst *));
	memset(definition_block, 0, register_total * sizeof(uint32_t));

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
				rv_note_use(isel->use_count, &inst->a[operand_number]);

			/* A call also reads its callee, its arguments and the address its result goes to. */
			if (inst->op == IR_CALL) {
				rv_note_use(isel->use_count, &inst->call->callee);
				rv_note_use(isel->use_count, &inst->call->ret_address);
				for (number = 0;
				     number < inst->call->arg_count;
				     number++)
					rv_note_use(isel->use_count, &inst->call->args[number].value);
			}

			/* An inline assembly statement reads every operand it has, the address of an output slot included. */
			if (inst->op == IR_ASM && inst->inline_asm != NULL) {
				for (number = 0;
				     number < inst->inline_asm->operand_count;
				     number++)
					rv_note_use(isel->use_count, &inst->inline_asm->operands[number].value);
			}

			/* Remembers where the register is defined. */
			if (inst->result != 0) {
				definition_count[inst->result]++;
				definition[inst->result] = inst;
				definition_block[inst->result] = block_number;
			}
		}
	}

	/* The address of a slot, defined once in the block that uses it once as the address of a load or store, needs no register of its own. */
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

			if (definition[address]->op != IR_SLOTADDR)
				continue;

			if (definition_count[address] != 1 || isel->use_count[address] != 1)
				continue;

			if (definition_block[address] != block_number)
				continue;

			isel->folded_address[address] = definition[address];
		}
	}
}

/* Gives every IR register a virtual register of its class, or a slot for a long double, and every IR slot a machine slot. */
static void
rv_map_registers(
	struct rv_isel *isel)
{
	const struct ir_func *func;
	const struct ir_slot *ir_slot;
	const struct ir_param *param;
	struct cg_slot *slot;
	enum ir_type type;
	size_t register_total;
	uint32_t slot_count;
	uint32_t slot_number;
	uint32_t register_number;
	unsigned number;

	func = isel->func;
	register_total = (size_t)func->vreg_count + 1;
	slot_count = (uint32_t)func->slots.count;

	/* Makes the maps. */
	isel->vreg_map = zc_arena_alloc(isel->arena, register_total * sizeof(cg_reg), sizeof(cg_reg));
	isel->f128_slot = zc_arena_alloc(isel->arena, register_total * sizeof(int32_t), sizeof(int32_t));
	memset(isel->vreg_map, 0, register_total * sizeof(cg_reg));

	/* Creates the frame slots first and in order, so that IR slot n is machine slot n. */
	for (slot_number = 0;
	     slot_number < slot_count;
	     slot_number++) {
		ir_slot = ir_slot_at(func, slot_number);
		cg_slot_new(isel->out, ir_slot->size, ir_slot->align);

		/* The object's scope decides which other slots may share its bytes. */
		cg_slot_at(isel->out, slot_number)->scope = ir_slot->scope;
	}

	/* The registers fill a by-value aggregate parameter's slot eight bytes at a time, so the slot must be a multiple of eight. */
	for (number = 0;
	     number < func->params.count;
	     number++) {
		param = ir_param_at(func, number);
		if (param->type != IR_BLK)
			continue;

		slot = cg_slot_at(isel->out, param->slot);
		slot->size = cg_align_up(slot->size, 8);
	}

	/* Gives each register of the function its form. */
	for (register_number = 1;
	     register_number <= func->vreg_count;
	     register_number++) {
		type = ir_vreg_type(func, register_number);
		isel->f128_slot[register_number] = -1;

		switch (type) {
		case IR_I8:
		case IR_I16:
		case IR_I32:
		case IR_I64:
			isel->vreg_map[register_number] = cg_vreg_new(isel->out, RV_CLASS_GPR);
			break;

		case IR_F32:
		case IR_F64:
			isel->vreg_map[register_number] = cg_vreg_new(isel->out, RV_CLASS_FPR);
			break;

		case IR_F128:
			/* A long double never lives in a register: it has 16 bytes of frame. */
			isel->f128_slot[register_number] = (int32_t)cg_slot_new(isel->out, 16, 16);
			break;

		default:
			zc_internal_error(__FILE__, __LINE__, "register of a type riscv64 has no register for");
			break;
		}
	}
}

/* Copies one scalar parameter that arrives in a register to its virtual register. */
static void
rv_receive_register_scalar(
	struct rv_isel *isel,
	const struct ir_param *param,
	const struct rv_part *part)
{
	cg_reg vreg;

	vreg = isel->vreg_map[param->vreg];

	/* A floating value in a floating register is copied whole. */
	if (part->is_float) {
		if (param->type == IR_F32)
			rv_emit_rr(isel, RV_FMV_S, vreg, part->reg);
		else
			rv_emit_rr(isel, RV_FMV_D, vreg, part->reg);

		return;
	}

	/* A floating value that came in an integer register is moved over bit for bit. */
	if (param->type == IR_F32) {
		rv_emit_rr(isel, RV_FMV_W_X, vreg, part->reg);
		return;
	}

	if (param->type == IR_F64) {
		rv_emit_rr(isel, RV_FMV_D_X, vreg, part->reg);
		return;
	}

	/* An integer is copied; a narrow one is put back into the canonical form, since the caller extended it by the sign of its C type. */
	rv_emit_rr(isel, RV_MV, vreg, part->reg);
	if (param->type == IR_I8 || param->type == IR_I16)
		rv_canonicalize(isel, vreg, param->type);
}

/* Loads one scalar parameter that the caller left on the stack, at an offset from the first stack argument. */
static void
rv_receive_stack_scalar(
	struct rv_isel *isel,
	const struct ir_param *param,
	uint64_t offset)
{
	struct cg_operand source;
	cg_reg vreg;
	unsigned size;

	vreg = isel->vreg_map[param->vreg];
	size = ir_type_size(param->type);

	/* The stack arguments start at s0, the stack pointer of the entry. */
	source = cg_opd_mem(RV_S0, CG_REG_NONE, 1, (int64_t)offset, size);

	/* A floating value is one floating load; an integer is one sign-extending load, which is its canonical form. */
	if (param->type == IR_F32)
		rv_emit2(isel, RV_FLW, rv_reg_operand(vreg), source);
	else if (param->type == IR_F64)
		rv_emit2(isel, RV_FLD, rv_reg_operand(vreg), source);
	else
		rv_emit2(isel, rv_load_opcode(size), rv_reg_operand(vreg), source);
}

/* Lowers the entry: parameters from their ABI locations, the variadic save area. */
static void
rv_lower_entry(
	struct rv_isel *isel)
{
	const struct ir_func *func;
	const struct ir_param *param;
	const struct rv_arg_loc *loc;
	const struct rv_part *part;
	struct cg_operand object;
	struct cg_operand source;
	struct cg_operand destination;
	enum ir_type *types;
	const struct ir_agg **aggs;
	cg_reg *pointers;
	cg_reg pointer;
	unsigned count;
	unsigned number;
	unsigned part_number;
	unsigned align;
	uint32_t slot;

	func = isel->func;
	count = (unsigned)func->params.count;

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
		pointers[number] = CG_REG_NONE;
	}

	rv_layout_call(count, types, (const struct ir_agg *const *)aggs, NULL, func->ret_type, func->ret_agg, isel->arena, &isel->params);

	/* A result in memory comes with its address in a0; keep it for the return. */
	if (isel->params.ret.hidden_result) {
		isel->hidden_result = rv_new_register(isel, RV_CLASS_GPR);
		rv_emit_rr(isel, RV_MV, isel->hidden_result, RV_A0);
	}

	/* A variadic function saves every argument register in its save area, named ones too, before any other work. */
	if (func->variadic) {
		slot = cg_slot_new(isel->out, 0, RV_SAVE_MARK_ALIGN);
		isel->save_mark_slot = (int32_t)slot;
		isel->out->target_flags |= RV_FUNC_SAVE_AREA;
		for (number = 0;
		     number < 8;
		     number++)
			rv_emit2(isel, RV_SD, cg_opd_slot(slot, 8 * (int64_t)number, 8), rv_reg_operand(rv_gp_argument_registers[number]));
	}

	/* Takes everything that arrives in registers first: a later copy may call memcpy, which would destroy the argument registers. */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		loc = &isel->params.args[number];

		if (param->type == IR_BLK && loc->part_count == 0)
			continue;

		if (param->type == IR_BLK && loc->by_reference) {
			/* An aggregate that came by reference is copied in the second pass; its address is kept. */
			part = &loc->parts[0];
			if (part->reg != CG_REG_NONE) {
				pointers[number] = rv_new_register(isel, RV_CLASS_GPR);
				rv_emit_rr(isel, RV_MV, pointers[number], part->reg);
			}
		} else if (param->type == IR_BLK) {
			/* An aggregate is rebuilt in its slot from the registers of its parts. */
			object = cg_opd_slot(param->slot, 0, 8);
			for (part_number = 0;
			     part_number < loc->part_count;
			     part_number++) {
				part = &loc->parts[part_number];
				if (part->reg != CG_REG_NONE)
					rv_store_part(isel, &object, part, part->reg, param->agg->align);
			}
		} else if (param->type == IR_F128) {
			/* A long double comes as two integer words, which go to its slot. */
			object = cg_opd_slot((uint32_t)isel->f128_slot[param->vreg], 0, 16);
			for (part_number = 0;
			     part_number < loc->part_count;
			     part_number++) {
				part = &loc->parts[part_number];
				if (part->reg != CG_REG_NONE)
					rv_store_part(isel, &object, part, part->reg, 8);
			}
		} else if (loc->parts[0].reg != CG_REG_NONE) {
			/* A scalar in a register is copied to its virtual register. */
			rv_receive_register_scalar(isel, param, &loc->parts[0]);
		}
	}

	/* Then what the caller left on the stack, and the copies of aggregates that came by reference. */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		loc = &isel->params.args[number];

		if (param->type == IR_BLK && loc->part_count == 0)
			continue;

		if (param->type == IR_BLK && loc->by_reference) {
			/* The caller's copy is copied again into the parameter's slot, so that the parameter is a private object. */
			pointer = pointers[number];
			if (pointer == CG_REG_NONE) {
				pointer = rv_new_register(isel, RV_CLASS_GPR);
				source = cg_opd_mem(RV_S0, CG_REG_NONE, 1, (int64_t)loc->parts[0].stack_offset, 8);
				rv_emit2(isel, RV_LD, rv_reg_operand(pointer), source);
			}

			source = rv_memory(pointer, 0, -1, 8);
			destination = cg_opd_slot(param->slot, 0, 8);
			rv_copy_memory(isel, &destination, &source, param->agg->size, param->agg->align);
		} else if (param->type == IR_BLK || param->type == IR_F128) {
			/* The words of an aggregate or of a long double that are on the stack are copied into the object. */
			if (param->type == IR_BLK)
				object = cg_opd_slot(param->slot, 0, 8);
			else
				object = cg_opd_slot((uint32_t)isel->f128_slot[param->vreg], 0, 16);

			for (part_number = 0;
			     part_number < loc->part_count;
			     part_number++) {
				part = &loc->parts[part_number];
				if (part->reg != CG_REG_NONE)
					continue;

				source = cg_opd_mem(RV_S0, CG_REG_NONE, 1, (int64_t)part->stack_offset, part->size);
				destination = rv_memory_at(&object, (int64_t)part->value_offset, part->size);
				align = 8;
				if (param->type == IR_BLK)
					align = rv_offset_align(param->agg->align, part->value_offset);

				rv_copy_memory(isel, &destination, &source, part->size, align);
			}
		} else if (loc->parts[0].reg == CG_REG_NONE) {
			/* A scalar that did not fit in a register is loaded from the stack. */
			rv_receive_stack_scalar(isel, param, loc->parts[0].stack_offset);
		}
	}

	/* Goes on to the first IR block. */
	rv_emit1(isel, RV_J, cg_opd_block(isel->block_base));
}

/* Lowers one IR block. */
static void
rv_lower_block(
	struct rv_isel *isel,
	const struct ir_block *block)
{
	const struct ir_inst *inst;
	const struct ir_inst *next;
	uint32_t inst_count;
	uint32_t inst_number;
	int fused;

	/* The instructions of this block go to its machine block. */
	isel->current = rv_ir_block(isel, block->index);
	inst_count = ir_inst_count(block);

	/* Lowers the instructions in order; a comparison that fuses with the branch after it takes the branch with it. */
	for (inst_number = 0;
	     inst_number < inst_count;
	     inst_number++) {
		inst = ir_inst_at(block, inst_number);
		next = NULL;
		if (inst_number + 1 < inst_count)
			next = ir_inst_at(block, inst_number + 1);

		rv_lower_inst(isel, inst, next);

		fused = rv_branch_fused(isel, inst, next);
		if (!fused)
			fused = rv_load_extend_fused(isel, inst, next);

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
rv_lower_inst(
	struct rv_isel *isel,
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
		if (ir_type_is_float(inst->type))
			rv_fp_lower(isel, inst, next);
		else
			rv_lower_copy(isel, inst);
		break;

	case IR_CONST:
		if (ir_type_is_float(inst->type))
			rv_fp_lower(isel, inst, next);
		else
			rv_lower_constant(isel, inst);
		break;

	case IR_SLOTADDR:
		/* An address folded into its load or store makes no instruction. */
		if (isel->folded_address[inst->result] == NULL) {
			result = isel->vreg_map[inst->result];
			rv_emit2(isel, RV_SLOTADDR, rv_reg_operand(result), cg_opd_slot(inst->slot, 0, 8));
		}
		break;

	case IR_GLOBALADDR:
		result = isel->vreg_map[inst->result];
		rv_lower_global_address(isel, result, inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
		break;

	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_MULHU:
	case IR_MULHS:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
		rv_lower_binary(isel, inst);
		break;

	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
		rv_lower_division(isel, inst);
		break;

	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
		rv_lower_shift(isel, inst);
		break;

	case IR_NEG:
	case IR_NOT:
		rv_lower_unary(isel, inst);
		break;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_FNEG:
	case IR_FCMP:
	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
	case IR_FPEXT:
	case IR_FPTRUNC:
		rv_fp_lower(isel, inst, next);
		break;

	case IR_ICMP:
		branch = NULL;
		fused = rv_branch_fused(isel, inst, next);
		if (fused)
			branch = next;
		rv_lower_icmp(isel, inst, branch);
		break;

	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
		rv_lower_int_conversion(isel, inst);
		break;

	case IR_LOAD:
		if (ir_type_is_float(inst->type))
			rv_fp_lower(isel, inst, next);
		else if (rv_load_extend_fused(isel, inst, next))
			rv_lower_load_extend(isel, inst, next);
		else
			rv_lower_load(isel, inst);
		break;

	case IR_STORE:
		if (ir_type_is_float(inst->type))
			rv_fp_lower(isel, inst, next);
		else
			rv_lower_store(isel, inst);
		break;

	case IR_MEMCPY:
		rv_lower_memcpy(isel, &inst->a[0], &inst->a[1], inst->size, inst->align);
		break;

	case IR_MEMSET:
		rv_lower_memset(isel, &inst->a[0], &inst->a[1], inst->size, inst->align);
		break;

	case IR_ALLOCA:
		rv_lower_alloca(isel, inst);
		break;

	case IR_STACKSAVE:
		rv_lower_stacksave(isel, inst);
		break;

	case IR_FRAMEADDR:
		/* s0 is the frame pointer of every function. */
		rv_emit_rr(isel, RV_MV, isel->vreg_map[inst->result], RV_S0);
		break;

	case IR_RETADDR:
		/* ra is where the prologue of this frame saves it. */
		rv_emit2(isel, RV_LD, rv_reg_operand(isel->vreg_map[inst->result]),
			cg_opd_mem(RV_S0, CG_REG_NONE, 1, rv_saved_ra_offset(isel->out), 8));
		break;

	case IR_STACKRESTORE:
		rv_lower_stackrestore(isel, inst);
		break;

	case IR_ATOMIC_LOAD:
		rv_lower_atomic_load(isel, inst);
		break;

	case IR_ATOMIC_STORE:
		rv_lower_atomic_store(isel, inst);
		break;

	case IR_ATOMIC_RMW:
		rv_lower_atomic_rmw(isel, inst);
		break;

	case IR_CMPXCHG:
		rv_lower_cmpxchg(isel, inst);
		break;

	case IR_FENCE:
		rv_lower_fence(isel, inst);
		break;

	case IR_CALL:
		rv_lower_call(isel, inst);
		break;

	case IR_VASTART:
		rv_lower_vastart(isel, inst);
		break;

	case IR_VAARG:
		rv_lower_vaarg(isel, inst);
		break;

	case IR_VACOPY:
		/* The two va_list objects are plain pointers. */
		destination = rv_object_address(isel, &inst->a[0], 0, RV_VA_LIST_SIZE);
		source = rv_object_address(isel, &inst->a[1], 0, RV_VA_LIST_SIZE);
		rv_copy_memory(isel, &destination, &source, RV_VA_LIST_SIZE, 8);
		break;

	case IR_VAEND:
		/* The save area needs no release. */
		break;

	case IR_ASM:
		rv_lower_asm(isel, inst);
		break;

	case IR_BR:
	case IR_CBR:
	case IR_UNREACHABLE:
		rv_lower_branch(isel, inst);
		break;

	case IR_SWITCH:
		rv_lower_switch(isel, inst);
		break;

	case IR_RET:
		rv_lower_return(isel, inst);
		break;

	default:
		zc_error(isel->diag, &inst->loc, "%s: riscv64 has no lowering for the operation %s", isel->out->name, ir_op_name(inst->op));
		break;
	}
}

/* Extends the low size bytes of value to a signed 64-bit value. */
static int64_t
rv_sign_extend(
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

/* Tells whether a signed value fits the 12-bit immediate of an instruction. */
static int
rv_fits_imm12(
	int64_t value)
{
	if (value < RV_IMM12_MIN)
		return 0;

	if (value > RV_IMM12_MAX)
		return 0;

	/* Succeeded: the immediate field holds it. */
	return 1;
}

/* Returns a new virtual register of a class. */
cg_reg
rv_new_register(
	struct rv_isel *isel,
	unsigned reg_class)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, reg_class);

	/* Succeeded: the new register. */
	return reg;
}

/* Appends an instruction to the block being lowered. */
struct cg_inst *
rv_append(
	struct rv_isel *isel,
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

/* Returns a register operand of the full register width. */
struct cg_operand
rv_reg_operand(
	cg_reg reg)
{
	struct cg_operand operand;

	operand = cg_opd_reg(reg, 8);

	/* Succeeded: the operand. */
	return operand;
}

/* Returns an immediate operand of the full register width. */
struct cg_operand
rv_imm_operand(
	int64_t value)
{
	struct cg_operand operand;

	operand = cg_opd_imm(value, 8);

	/* Succeeded: the operand. */
	return operand;
}

/* Appends an instruction of one operand. */
void
rv_emit1(
	struct rv_isel *isel,
	uint32_t opcode,
	struct cg_operand first)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operand. */
	inst = rv_append(isel, opcode, 1);
	inst->op[0] = first;
}

/* Appends an instruction of two operands. */
void
rv_emit2(
	struct rv_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = rv_append(isel, opcode, 2);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Appends an instruction of three operands. */
void
rv_emit3(
	struct rv_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = rv_append(isel, opcode, 3);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Appends an instruction of two registers. */
void
rv_emit_rr(
	struct rv_isel *isel,
	uint32_t opcode,
	cg_reg dest,
	cg_reg source)
{
	rv_emit2(isel, opcode, rv_reg_operand(dest), rv_reg_operand(source));
}

/* Appends an instruction of three registers. */
void
rv_emit_rrr(
	struct rv_isel *isel,
	uint32_t opcode,
	cg_reg dest,
	cg_reg left,
	cg_reg right)
{
	rv_emit3(isel, opcode, rv_reg_operand(dest), rv_reg_operand(left), rv_reg_operand(right));
}

/* Appends an instruction of two registers and an immediate. */
void
rv_emit_rri(
	struct rv_isel *isel,
	uint32_t opcode,
	cg_reg dest,
	cg_reg source,
	int64_t immediate)
{
	rv_emit3(isel, opcode, rv_reg_operand(dest), rv_reg_operand(source), rv_imm_operand(immediate));
}

/* Appends an empty machine block and returns its number. */
static uint32_t
rv_new_block(
	struct rv_isel *isel)
{
	struct cg_block *block;

	/* Asks the function for the block. */
	block = cg_block_new(isel->out);

	/* Succeeded: the number of the new block. */
	return block->index;
}

/* Returns the machine block of an IR block. */
uint32_t
rv_ir_block(
	const struct rv_isel *isel,
	uint32_t block)
{
	/* The entry block comes first, so every IR block moves up by the base. */
	return block + isel->block_base;
}

/* Moves a constant into a register: the constant steps are chosen when the instruction is written out. */
void
rv_move_constant(
	struct rv_isel *isel,
	cg_reg dst,
	int64_t value)
{
	rv_emit2(isel, RV_LI, rv_reg_operand(dst), rv_imm_operand(value));
}

/* Adds a constant to a register: one addi when it fits, otherwise the constant is made in a register first. */
static void
rv_add_immediate(
	struct rv_isel *isel,
	cg_reg dest,
	cg_reg base,
	int64_t immediate)
{
	cg_reg constant;

	if (rv_fits_imm12(immediate)) {
		rv_emit_rri(isel, RV_ADDI, dest, base, immediate);
		return;
	}

	constant = rv_new_register(isel, RV_CLASS_GPR);
	rv_move_constant(isel, constant, immediate);
	rv_emit_rrr(isel, RV_ADD, dest, base, constant);
}

/* Writes the canonical form of a value of a narrow type into dest: the sign extension of its low bits. */
static void
rv_canonicalize_from(
	struct rv_isel *isel,
	cg_reg dest,
	cg_reg source,
	enum ir_type type)
{
	/* An 8-bit or 16-bit value is shifted to the top of the register and back, which extends its sign. */
	if (type == IR_I8) {
		rv_emit_rri(isel, RV_SLLI, dest, source, 56);
		rv_emit_rri(isel, RV_SRAI, dest, dest, 56);
		return;
	}

	if (type == IR_I16) {
		rv_emit_rri(isel, RV_SLLI, dest, source, 48);
		rv_emit_rri(isel, RV_SRAI, dest, dest, 48);
		return;
	}

	/* A 32-bit value is the sign extension of the low word, which addiw makes. */
	if (type == IR_I32) {
		rv_emit_rri(isel, RV_ADDIW, dest, source, 0);
		return;
	}

	/* A 64-bit value is its own canonical form. */
	if (dest != source)
		rv_emit_rr(isel, RV_MV, dest, source);
}

/* Puts a register back into the canonical extended form of its type. */
void
rv_canonicalize(
	struct rv_isel *isel,
	cg_reg reg,
	enum ir_type type)
{
	rv_canonicalize_from(isel, reg, reg, type);
}

/* Returns a register that holds a value of a narrow type zero-extended to 64 bits. */
cg_reg
rv_zero_extended(
	struct rv_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	cg_reg source;
	cg_reg extended;
	uint64_t mask;
	unsigned size;
	unsigned shift;

	size = ir_type_size(type);

	/* A constant is extended here. */
	if (operand->kind == IR_OPD_IMM) {
		mask = ~(uint64_t)0;
		if (size < 8)
			mask = ((uint64_t)1 << (size * 8)) - 1;

		if ((operand->u.imm & mask) == 0)
			return RV_ZERO;

		extended = rv_new_register(isel, RV_CLASS_GPR);
		rv_move_constant(isel, extended, (int64_t)(operand->u.imm & mask));
		return extended;
	}

	/* A full-width value needs no extension. */
	source = rv_value(isel, operand, type);
	if (size >= 8)
		return source;

	/* A byte is masked; a wider value is shifted to the top of the register and back. */
	extended = rv_new_register(isel, RV_CLASS_GPR);
	if (size == 1) {
		rv_emit_rri(isel, RV_ANDI, extended, source, 255);
		return extended;
	}

	shift = 64 - size * 8;
	rv_emit_rri(isel, RV_SLLI, extended, source, (int64_t)shift);
	rv_emit_rri(isel, RV_SRLI, extended, extended, (int64_t)shift);

	/* Succeeded: the zero-extended register. */
	return extended;
}

/* Returns the MIR operand of an IR value in a register: a constant is made in one, and a zero is the zero register. */
cg_reg
rv_value(
	struct rv_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	cg_reg reg;
	int64_t constant;
	unsigned size;

	size = ir_type_size(type);

	/* Takes the value by what the operand is. */
	switch (operand->kind) {
	case IR_OPD_VREG:
		/* A register of the function; a long double has no register. */
		reg = isel->vreg_map[operand->u.vreg];
		if (reg == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "value of a type that has no register");
		break;

	case IR_OPD_IMM:
		/* A constant is its low bits, as a signed value of the width; zero is the zero register. */
		constant = rv_sign_extend(operand->u.imm, size);
		if (constant == 0) {
			reg = RV_ZERO;
		} else {
			reg = rv_new_register(isel, RV_CLASS_GPR);
			rv_move_constant(isel, reg, constant);
		}
		break;

	case IR_OPD_GLOBAL:
		/* The address of a symbol is made in a register. */
		reg = rv_new_register(isel, RV_CLASS_GPR);
		rv_lower_global_address(isel, reg, operand->u.global.symbol, operand->u.global.offset);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that is no value");
		reg = CG_REG_NONE;
		break;
	}

	/* Succeeded: the register. */
	return reg;
}

/* Returns the base register, displacement and frame slot of base plus offset, so that the displacement fits the 12-bit field of a load or store unless the address is a slot. */
void
rv_address(
	struct rv_isel *isel,
	const struct ir_operand *base,
	int64_t offset,
	cg_reg *base_reg,
	int64_t *disp,
	int32_t *slot)
{
	const struct ir_inst *definition;
	cg_reg far_reg;

	*base_reg = CG_REG_NONE;
	*disp = offset;
	*slot = -1;

	/* Finds the register or the slot the address is made of. */
	switch (base->kind) {
	case IR_OPD_GLOBAL:
		/* The address of a symbol is made in a register; the symbol's own offset goes with it. */
		*base_reg = rv_new_register(isel, RV_CLASS_GPR);
		rv_lower_global_address(isel, *base_reg, base->u.global.symbol, base->u.global.offset);
		break;

	case IR_OPD_VREG:
		/* The address of a slot that was folded names the slot directly; the frame layout resolves its displacement. */
		definition = isel->folded_address[base->u.vreg];
		if (definition != NULL) {
			*slot = (int32_t)definition->slot;
			return;
		}

		*base_reg = isel->vreg_map[base->u.vreg];
		break;

	case IR_OPD_IMM:
		/* A constant address is put in a register. */
		*base_reg = rv_new_register(isel, RV_CLASS_GPR);
		rv_move_constant(isel, *base_reg, (int64_t)base->u.imm);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that is no address");
		break;
	}

	/* An offset that fits the displacement is part of the access. */
	if (rv_fits_imm12(offset))
		return;

	/* A larger offset is added to the base in a register of its own. */
	far_reg = rv_new_register(isel, RV_CLASS_GPR);
	rv_move_constant(isel, far_reg, offset);
	rv_emit_rrr(isel, RV_ADD, far_reg, *base_reg, far_reg);
	*base_reg = far_reg;
	*disp = 0;
}

/* Returns the memory operand at a base register, a slot or both with a displacement. */
struct cg_operand
rv_memory(
	cg_reg base,
	int64_t disp,
	int32_t slot,
	unsigned size)
{
	struct cg_operand memory;

	/* A slot is named by its number and has no base register. */
	if (slot >= 0)
		memory = cg_opd_slot((uint32_t)slot, disp, size);
	else
		memory = cg_opd_mem(base, CG_REG_NONE, 1, disp, size);

	/* Succeeded: the memory operand. */
	return memory;
}

/* Returns a memory operand moved by extra bytes and accessing size bytes. */
static struct cg_operand
rv_memory_at(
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

/* Makes a memory operand reach every byte of an object of size bytes with 12-bit displacements, by putting the address in a register when it cannot. */
static void
rv_settle_memory(
	struct rv_isel *isel,
	struct cg_operand *memory,
	uint64_t size)
{
	cg_reg address;
	int64_t disp;

	/* A slot and the frame register are corrected by the frame layout, which has the temporary for it. */
	if (memory->u.mem.slot >= 0 || memory->u.mem.base == RV_S0)
		return;

	disp = memory->u.mem.disp;
	if (disp >= RV_IMM12_MIN && disp + (int64_t)size - 1 <= RV_IMM12_MAX)
		return;

	/* The sum of the base and the displacement is made in a register. */
	address = rv_new_register(isel, RV_CLASS_GPR);
	rv_add_immediate(isel, address, memory->u.mem.base, disp);
	memory->u.mem.base = address;
	memory->u.mem.disp = 0;
}

/* Returns a register that holds the address of a memory operand. */
static cg_reg
rv_memory_address(
	struct rv_isel *isel,
	const struct cg_operand *memory)
{
	cg_reg reg;

	/* A plain register base needs no computation. */
	if (memory->u.mem.slot < 0 &&
	    memory->u.mem.disp == 0 &&
	    memory->u.mem.base != CG_REG_NONE &&
	    memory->u.mem.base != RV_S0)
		return memory->u.mem.base;

	/* The address of a slot is made by the frame layout. */
	reg = rv_new_register(isel, RV_CLASS_GPR);
	if (memory->u.mem.slot >= 0) {
		rv_emit2(isel, RV_SLOTADDR, rv_reg_operand(reg), rv_memory_at(memory, 0, 8));
		return reg;
	}

	/* Any other address is the base plus the displacement. */
	rv_add_immediate(isel, reg, memory->u.mem.base, memory->u.mem.disp);

	/* Succeeded: the register that holds the address. */
	return reg;
}

/* Returns the memory operand of an object of size bytes at base plus offset, reachable by 12-bit displacements. */
struct cg_operand
rv_object_address(
	struct rv_isel *isel,
	const struct ir_operand *base,
	int64_t offset,
	uint64_t size)
{
	struct cg_operand memory;
	cg_reg base_reg;
	int64_t disp;
	int32_t slot;

	rv_address(isel, base, offset, &base_reg, &disp, &slot);
	memory = rv_memory(base_reg, disp, slot, 8);

	/* Only the first bytes of an object are reached by displacements: a block larger than the inline limit is copied by the library. */
	if (size > RV_INLINE_BLOCK_LIMIT)
		size = RV_INLINE_BLOCK_LIMIT;

	rv_settle_memory(isel, &memory, size);

	/* Succeeded: the object. */
	return memory;
}

/* Returns the load instruction that reads size bytes and extends the sign. */
static uint32_t
rv_load_opcode(
	unsigned size)
{
	if (size == 1)
		return RV_LB;

	if (size == 2)
		return RV_LH;

	if (size == 4)
		return RV_LW;

	if (size != 8)
		zc_internal_error(__FILE__, __LINE__, "load of a size that is no power of two up to eight");

	return RV_LD;
}

/* Returns the store instruction that writes size bytes. */
static uint32_t
rv_store_opcode(
	unsigned size)
{
	if (size == 1)
		return RV_SB;

	if (size == 2)
		return RV_SH;

	if (size == 4)
		return RV_SW;

	if (size != 8)
		zc_internal_error(__FILE__, __LINE__, "store of a size that is no power of two up to eight");

	return RV_SD;
}

/* Returns the largest piece (8, 4, 2 or 1 bytes) that accesses at an alignment and no more than the bytes that remain. */
static unsigned
rv_piece_size(
	uint64_t remaining,
	unsigned align)
{
	unsigned limit;

	/* The alignment limits the width of an access; an unknown alignment is a byte. */
	limit = 1;
	if (align >= 8)
		limit = 8;
	else if (align >= 4)
		limit = 4;
	else if (align >= 2)
		limit = 2;

	if (remaining >= 8 && limit >= 8)
		return 8;

	if (remaining >= 4 && limit >= 4)
		return 4;

	if (remaining >= 2 && limit >= 2)
		return 2;

	/* Succeeded: one byte. */
	return 1;
}

/* Copies a block of memory inline in pieces of 8, 4, 2 and 1 bytes, or by a call to memcpy when it is large. */
void
rv_copy_memory(
	struct rv_isel *isel,
	const struct cg_operand *dst,
	const struct cg_operand *src,
	uint64_t size,
	unsigned align)
{
	struct cg_operand destination;
	struct cg_operand source;
	cg_reg temporary;
	cg_reg dst_reg;
	cg_reg src_reg;
	cg_reg length;
	uint64_t offset;
	unsigned piece;

	/* A large block is copied by the library. */
	if (size > RV_INLINE_BLOCK_LIMIT) {
		dst_reg = rv_memory_address(isel, dst);
		src_reg = rv_memory_address(isel, src);
		length = rv_new_register(isel, RV_CLASS_GPR);
		rv_move_constant(isel, length, (int64_t)size);
		rv_lower_runtime_call(isel, "memcpy", dst_reg, src_reg, length, IR_I64);
		return;
	}

	/* Makes every byte of both blocks reachable. */
	destination = *dst;
	source = *src;
	rv_settle_memory(isel, &destination, size);
	rv_settle_memory(isel, &source, size);

	/* Moves the block through one register, a piece at a time from the low end. */
	temporary = rv_new_register(isel, RV_CLASS_GPR);
	offset = 0;
	while (offset < size) {
		piece = rv_piece_size(size - offset, align);
		rv_emit2(isel, rv_load_opcode(piece), rv_reg_operand(temporary), rv_memory_at(&source, (int64_t)offset, piece));
		rv_emit2(isel, rv_store_opcode(piece), rv_memory_at(&destination, (int64_t)offset, piece), rv_reg_operand(temporary));
		offset += piece;
	}
}

/* Fills a block of memory inline with the bytes of a register, a piece of 8, 4, 2 or 1 bytes at a time. */
static void
rv_fill_memory(
	struct rv_isel *isel,
	const struct cg_operand *dst,
	cg_reg pattern,
	uint64_t size,
	unsigned align)
{
	struct cg_operand destination;
	uint64_t offset;
	unsigned piece;

	/* Makes every byte of the block reachable. */
	destination = *dst;
	rv_settle_memory(isel, &destination, size);

	/* Writes the low bytes of the pattern register; every byte of it is the same. */
	offset = 0;
	while (offset < size) {
		piece = rv_piece_size(size - offset, align);
		rv_emit2(isel, rv_store_opcode(piece), rv_memory_at(&destination, (int64_t)offset, piece), rv_reg_operand(pattern));
		offset += piece;
	}
}

/*
 * Tells whether a comparison and the conditional branch after it become one
 * conditional branch: the branch tests nothing but the comparison's result,
 * and that result has no other use.
 */
int
rv_branch_fused(
	const struct rv_isel *isel,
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

	/* Succeeded: one conditional branch. */
	return 1;
}

/*
 * Tells whether a symbol is bound in this module.
 *
 * Such a symbol cannot be replaced by another module's definition, so its
 * address needs no GOT slot.  A non-weak undefined symbol with hidden or
 * internal visibility must be defined in the same linked output, so it needs
 * no GOT slot either.
 */
static int
rv_symbol_is_local(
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

/* Lowers the address of a symbol: auipc and addi for local definitions, a GOT load otherwise. */
static void
rv_lower_global_address(
	struct rv_isel *isel,
	cg_reg result,
	uint32_t symbol,
	int64_t offset)
{
	const struct ir_symbol *definition;
	cg_reg far_reg;
	int local;

	/* A thread-local symbol is reached through the thread pointer. */
	definition = ir_symbol_at(isel->module, symbol);
	if (definition->thread_local) {
		rv_lower_tls_address(isel, result, symbol, offset);
		return;
	}

	/* A symbol bound in this module is one pc-relative pair, with the offset in the relocation. */
	local = rv_symbol_is_local(isel->module, symbol);
	if (local) {
		rv_emit2(isel, RV_LA, rv_reg_operand(result), cg_opd_sym(symbol + 1, offset, CG_REF_PCREL));
		return;
	}

	/* Any other symbol's address is read from its GOT slot, and the offset is added to it. */
	rv_emit2(isel, RV_LA, rv_reg_operand(result), cg_opd_sym(symbol + 1, 0, CG_REF_GOT));
	if (offset == 0)
		return;

	if (rv_fits_imm12(offset)) {
		rv_emit_rri(isel, RV_ADDI, result, result, offset);
		return;
	}

	far_reg = rv_new_register(isel, RV_CLASS_GPR);
	rv_move_constant(isel, far_reg, offset);
	rv_emit_rrr(isel, RV_ADD, result, result, far_reg);
}

/* Lowers a copy of a register, a constant or a symbol address. */
static void
rv_lower_copy(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	unsigned size;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);

	/* The address of a symbol is made in the result. */
	if (inst->a[0].kind == IR_OPD_GLOBAL) {
		rv_lower_global_address(isel, result, inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
		return;
	}

	/* A constant is made in the result. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		rv_move_constant(isel, result, rv_sign_extend(inst->a[0].u.imm, size));
		return;
	}

	/* A register is moved unless it is the result itself. */
	source = rv_value(isel, &inst->a[0], inst->type);
	if (source != result)
		rv_emit_rr(isel, RV_MV, result, source);
}

/* Lowers an integer constant. */
static void
rv_lower_constant(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	unsigned size;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);

	/* The value is the signed form of its width, which is the canonical form of the register. */
	rv_move_constant(isel, result, rv_sign_extend(inst->imm_low, size));
}

/* Lowers a three-address integer operation: the immediate form when the second operand fits, a register otherwise. */
static void
rv_lower_binary(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_operand *first;
	const struct ir_operand *second;
	cg_reg result;
	cg_reg left;
	cg_reg right;
	uint32_t register_opcode;
	uint32_t immediate_opcode;
	int64_t immediate;
	int has_immediate;
	unsigned size;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);
	first = &inst->a[0];
	second = &inst->a[1];

	/* A constant first operand of an operation that does not care about the order goes second, where an immediate form takes it. */
	if (inst->op != IR_SUB && first->kind == IR_OPD_IMM && second->kind != IR_OPD_IMM) {
		first = &inst->a[1];
		second = &inst->a[0];
	}

	/* Picks the instructions: the 32-bit forms for a 32-bit value, the 64-bit forms for the rest (a narrower value is put back after). */
	register_opcode = RV_ADD;
	immediate_opcode = RV_ADDI;
	switch (inst->op) {
	case IR_ADD:
		if (size == 4) {
			register_opcode = RV_ADDW;
			immediate_opcode = RV_ADDIW;
		}
		break;

	case IR_SUB:
		register_opcode = RV_SUB;
		if (size == 4) {
			register_opcode = RV_SUBW;
			immediate_opcode = RV_ADDIW;
		}
		break;

	case IR_MUL:
		register_opcode = RV_MUL;
		immediate_opcode = 0;
		if (size == 4)
			register_opcode = RV_MULW;
		break;

	case IR_MULHU:
		register_opcode = RV_MULHU;
		immediate_opcode = 0;
		break;

	case IR_MULHS:
		register_opcode = RV_MULH;
		immediate_opcode = 0;
		break;

	case IR_AND:
		register_opcode = RV_AND;
		immediate_opcode = RV_ANDI;
		break;

	case IR_OR:
		register_opcode = RV_OR;
		immediate_opcode = RV_ORI;
		break;

	default:
		register_opcode = RV_XOR;
		immediate_opcode = RV_XORI;
		break;
	}

	/* Works out whether the second operand is an immediate the instruction can hold; a subtraction adds the negative. */
	has_immediate = 0;
	immediate = 0;
	if (second->kind == IR_OPD_IMM && immediate_opcode != 0) {
		immediate = rv_sign_extend(second->u.imm, size);
		if (inst->op == IR_SUB) {
			if (immediate >= -2047 && immediate <= 2048) {
				has_immediate = 1;
				immediate = -immediate;
			}
		} else if (rv_fits_imm12(immediate)) {
			has_immediate = 1;
		}
	}

	/* The first operand is in a register in both forms. */
	left = rv_value(isel, first, inst->type);
	if (has_immediate) {
		rv_emit_rri(isel, immediate_opcode, result, left, immediate);
	} else {
		right = rv_value(isel, second, inst->type);
		rv_emit_rrr(isel, register_opcode, result, left, right);
	}

	/* An 8-bit or 16-bit result that may have left its range is put back into the canonical form. */
	if (size < 4 && (inst->op == IR_ADD || inst->op == IR_SUB || inst->op == IR_MUL))
		rv_canonicalize(isel, result, inst->type);
}

/* Lowers a negation or a complement. */
static void
rv_lower_unary(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	unsigned size;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);
	source = rv_value(isel, &inst->a[0], inst->type);

	/* A complement flips every bit, which keeps the canonical form. */
	if (inst->op == IR_NOT) {
		rv_emit_rri(isel, RV_XORI, result, source, -1);
		return;
	}

	/* A negation subtracts from zero. */
	if (size == 4) {
		rv_emit_rrr(isel, RV_SUBW, result, RV_ZERO, source);
		return;
	}

	rv_emit_rrr(isel, RV_SUB, result, RV_ZERO, source);
	if (size < 4)
		rv_canonicalize(isel, result, inst->type);
}

/* Lowers division and remainder with the M extension, the 32-bit forms for I32. */
static void
rv_lower_division(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg left;
	cg_reg right;
	uint32_t opcode;
	unsigned size;
	int is_signed;
	int wants_remainder;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);
	is_signed = 0;
	if (inst->op == IR_SDIV || inst->op == IR_SREM)
		is_signed = 1;

	wants_remainder = 0;
	if (inst->op == IR_SREM || inst->op == IR_UREM)
		wants_remainder = 1;

	/* Picks the instruction: the 32-bit forms for a 32-bit value, the 64-bit forms for the rest. */
	if (is_signed && wants_remainder)
		opcode = RV_REM;
	else if (is_signed)
		opcode = RV_DIV;
	else if (wants_remainder)
		opcode = RV_REMU;
	else
		opcode = RV_DIVU;

	if (size == 4) {
		if (is_signed && wants_remainder)
			opcode = RV_REMW;
		else if (is_signed)
			opcode = RV_DIVW;
		else if (wants_remainder)
			opcode = RV_REMUW;
		else
			opcode = RV_DIVUW;
	}

	/* A narrow unsigned value is divided as its zero extension; the signed forms read the canonical register as it is. */
	if (size < 4 && !is_signed) {
		left = rv_zero_extended(isel, &inst->a[0], inst->type);
		right = rv_zero_extended(isel, &inst->a[1], inst->type);
	} else {
		left = rv_value(isel, &inst->a[0], inst->type);
		right = rv_value(isel, &inst->a[1], inst->type);
	}

	rv_emit_rrr(isel, opcode, result, left, right);

	/* A narrow result is put back into the canonical form. */
	if (size < 4)
		rv_canonicalize(isel, result, inst->type);
}

/* Lowers a shift, the 32-bit forms for I32. */
static void
rv_lower_shift(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg value;
	cg_reg count;
	uint32_t register_opcode;
	uint32_t immediate_opcode;
	uint64_t amount;
	unsigned size;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);

	/* Picks the instructions by the kind of shift and the width: the 32-bit forms read the low word, the others the whole register. */
	if (inst->op == IR_SHL) {
		register_opcode = RV_SLL;
		immediate_opcode = RV_SLLI;
		if (size == 4) {
			register_opcode = RV_SLLW;
			immediate_opcode = RV_SLLIW;
		}
	} else if (inst->op == IR_LSHR) {
		register_opcode = RV_SRL;
		immediate_opcode = RV_SRLI;
		if (size == 4) {
			register_opcode = RV_SRLW;
			immediate_opcode = RV_SRLIW;
		}
	} else {
		register_opcode = RV_SRA;
		immediate_opcode = RV_SRAI;
		if (size == 4) {
			register_opcode = RV_SRAW;
			immediate_opcode = RV_SRAIW;
		}
	}

	/* A logical shift of a narrow value shifts its zero extension, so that no sign bits come down. */
	if (inst->op == IR_LSHR && size < 4)
		value = rv_zero_extended(isel, &inst->a[0], inst->type);
	else
		value = rv_value(isel, &inst->a[0], inst->type);

	/* A constant count is part of the instruction, reduced to the width of the register; any other count is read from a register. */
	if (inst->a[1].kind == IR_OPD_IMM) {
		amount = inst->a[1].u.imm & 63U;
		if (size == 4)
			amount &= 31U;

		rv_emit_rri(isel, immediate_opcode, result, value, (int64_t)amount);
	} else {
		count = rv_value(isel, &inst->a[1], inst->type);
		rv_emit_rrr(isel, register_opcode, result, value, count);
	}

	/* A narrow result that may have left its range is put back; the arithmetic shift of a canonical value stays in it. */
	if (size < 4 && inst->op != IR_ASHR)
		rv_canonicalize(isel, result, inst->type);
}

/* Lowers an integer comparison, fused with its branch when it is next. */
static void
rv_lower_icmp(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	cg_reg result;
	cg_reg left;
	cg_reg right;
	cg_reg difference;
	struct cg_inst *jump;
	int is_unsigned;
	int64_t immediate;
	unsigned condition;

	if ((unsigned)inst->cond >= 10U)
		zc_internal_error(__FILE__, __LINE__, "integer comparison with a floating condition");

	condition = (unsigned)inst->cond;

	/* A fused branch compares in the branch itself; the conditions that have no instruction swap the operands. */
	if (branch != NULL) {
		left = rv_value(isel, &inst->a[0], inst->type);
		right = rv_value(isel, &inst->a[1], inst->type);
		if (rv_branch_swap[condition]) {
			difference = left;
			left = right;
			right = difference;
		}

		jump = rv_append(isel, RV_BCC, 4);
		jump->op[0] = rv_imm_operand((int64_t)rv_branch_condition[condition]);
		jump->op[1] = rv_reg_operand(left);
		jump->op[2] = rv_reg_operand(right);
		jump->op[3] = cg_opd_block(rv_ir_block(isel, branch->a[1].u.block));
		rv_emit1(isel, RV_J, cg_opd_block(rv_ir_block(isel, branch->a[2].u.block)));
		return;
	}

	/* Any other comparison makes its 0 or 1 in the result. */
	result = isel->vreg_map[inst->result];
	is_unsigned = 0;
	if (condition >= (unsigned)IR_ULT)
		is_unsigned = 1;

	left = rv_value(isel, &inst->a[0], inst->type);

	if (condition == (unsigned)IR_EQ || condition == (unsigned)IR_NE) {
		/* Equal is a zero difference; different is a difference that is not zero. */
		right = rv_value(isel, &inst->a[1], inst->type);
		difference = rv_new_register(isel, RV_CLASS_GPR);
		rv_emit_rrr(isel, RV_SUB, difference, left, right);
		if (condition == (unsigned)IR_EQ)
			rv_emit_rri(isel, RV_SLTIU, result, difference, 1);
		else
			rv_emit_rrr(isel, RV_SLTU, result, RV_ZERO, difference);
		return;
	}

	if (condition == (unsigned)IR_SLT || condition == (unsigned)IR_SGE || condition == (unsigned)IR_ULT || condition == (unsigned)IR_UGE) {
		/* Less than is one instruction, with the immediate form when the second operand fits; greater or equal is its inverse. */
		immediate = 0;
		if (inst->a[1].kind == IR_OPD_IMM)
			immediate = rv_sign_extend(inst->a[1].u.imm, ir_type_size(inst->type));

		if (inst->a[1].kind == IR_OPD_IMM && rv_fits_imm12(immediate)) {
			if (is_unsigned)
				rv_emit_rri(isel, RV_SLTIU, result, left, immediate);
			else
				rv_emit_rri(isel, RV_SLTI, result, left, immediate);
		} else {
			right = rv_value(isel, &inst->a[1], inst->type);
			if (is_unsigned)
				rv_emit_rrr(isel, RV_SLTU, result, left, right);
			else
				rv_emit_rrr(isel, RV_SLT, result, left, right);
		}

		if (condition == (unsigned)IR_SGE || condition == (unsigned)IR_UGE)
			rv_emit_rri(isel, RV_XORI, result, result, 1);
		return;
	}

	/* Greater than is less than with the operands swapped; less or equal is its inverse. */
	right = rv_value(isel, &inst->a[1], inst->type);
	if (is_unsigned)
		rv_emit_rrr(isel, RV_SLTU, result, right, left);
	else
		rv_emit_rrr(isel, RV_SLT, result, right, left);

	if (condition == (unsigned)IR_SLE || condition == (unsigned)IR_ULE)
		rv_emit_rri(isel, RV_XORI, result, result, 1);
}

/* Lowers sign extension, zero extension and truncation. */
static void
rv_lower_int_conversion(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	int64_t value;
	unsigned to_size;
	unsigned from_size;
	unsigned shift;

	result = isel->vreg_map[inst->result];
	to_size = ir_type_size(inst->type);
	from_size = ir_type_size(inst->from_type);

	/* A constant is converted here. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		if (inst->op == IR_ZEXT) {
			value = (int64_t)inst->a[0].u.imm;
			if (from_size < 8)
				value = (int64_t)(inst->a[0].u.imm & (((uint64_t)1 << (from_size * 8)) - 1));
		} else if (inst->op == IR_SEXT) {
			value = rv_sign_extend(inst->a[0].u.imm, from_size);
		} else {
			value = rv_sign_extend(inst->a[0].u.imm, to_size);
		}

		rv_move_constant(isel, result, value);
		return;
	}

	source = rv_value(isel, &inst->a[0], inst->from_type);

	/* A sign extension changes nothing: every narrow value is already extended in its register. */
	if (inst->op == IR_SEXT) {
		rv_emit_rr(isel, RV_MV, result, source);
		return;
	}

	/* A truncation puts the low bits of the source into the canonical form of the narrower type. */
	if (inst->op == IR_TRUNC) {
		rv_canonicalize_from(isel, result, source, inst->type);
		return;
	}

	/* A zero extension clears the bits above the source's width. */
	if (from_size == 1) {
		rv_emit_rri(isel, RV_ANDI, result, source, 255);
		return;
	}

	shift = 64 - from_size * 8;
	rv_emit_rri(isel, RV_SLLI, result, source, (int64_t)shift);
	rv_emit_rri(isel, RV_SRLI, result, result, (int64_t)shift);
}

/* Lowers a load of each size. */
static void
rv_lower_load(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand memory;
	cg_reg base;
	int64_t disp;
	int32_t slot;
	unsigned size;
	unsigned align;

	size = ir_type_size(inst->type);

	/* A value whose alignment is less than its size is read in pieces no wider than the alignment, as a CPU that traps such an access needs, and then extended. */
	align = inst->align;
	if (align == 0)
		align = size;

	if (align < size) {
		memory = rv_object_address(isel, &inst->a[0], inst->offset, size);
		rv_load_pieces(isel, isel->vreg_map[inst->result], &memory, size, align);
		rv_canonicalize(isel, isel->vreg_map[inst->result], inst->type);
		return;
	}

	/* The loads extend the sign, which is the canonical form of the register. */
	rv_address(isel, &inst->a[0], inst->offset, &base, &disp, &slot);
	rv_emit2(isel, rv_load_opcode(size), rv_reg_operand(isel->vreg_map[inst->result]), rv_memory(base, disp, slot, size));
}

/* Tells whether an IR_LOAD and the following ZEXT or SEXT combine into one extending load. */
static int
rv_load_extend_fused(
	const struct rv_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	unsigned size;
	unsigned align;

	if ((isel->func->passes & IR_PASS_DROP_EXTEND) == 0)
		return 0;

	if (next == NULL || inst->op != IR_LOAD || ir_type_is_float(inst->type) || inst->result == 0)
		return 0;

	if (next->op != IR_ZEXT && next->op != IR_SEXT)
		return 0;

	if (next->a[0].kind != IR_OPD_VREG || next->a[0].u.vreg != inst->result)
		return 0;

	if (isel->def_count[inst->result] != 1 || isel->use_count[inst->result] != 1)
		return 0;

	/* Unaligned loads read byte or halfword pieces and keep their separate canonicalization. */
	size = ir_type_size(inst->type);
	align = inst->align;
	if (align == 0)
		align = size;

	if (align < size)
		return 0;

	/* lwu zero-extends 32 bits to 64, which is only valid when the result is I64. */
	if (next->op == IR_ZEXT && size == 4 && next->type != IR_I64)
		return 0;

	/* Succeeded: the load and extension lower as one instruction. */
	return 1;
}

/* Lowers a fused IR_LOAD followed immediately by IR_ZEXT or IR_SEXT into one instruction. */
static void
rv_lower_load_extend(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	cg_reg base;
	int64_t disp;
	int32_t slot;
	unsigned size;
	uint32_t opcode;

	size = ir_type_size(inst->type);
	if (next->op == IR_ZEXT)
		opcode = rv_load_zero_opcode(size);
	else
		opcode = rv_load_opcode(size);

	rv_address(isel, &inst->a[0], inst->offset, &base, &disp, &slot);
	rv_emit2(isel, opcode, rv_reg_operand(isel->vreg_map[next->result]), rv_memory(base, disp, slot, size));
}

/* Lowers a store of each size. */
static void
rv_lower_store(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand memory;
	cg_reg base;
	cg_reg value;
	int64_t disp;
	int32_t slot;
	unsigned size;
	unsigned align;

	size = ir_type_size(inst->type);

	/* The value is in a register; a zero is the zero register. */
	value = rv_value(isel, &inst->a[1], inst->type);

	/* A value whose alignment is less than its size is written in pieces no wider than the alignment. */
	align = inst->align;
	if (align == 0)
		align = size;

	if (align < size) {
		memory = rv_object_address(isel, &inst->a[0], inst->offset, size);
		rv_store_pieces(isel, &memory, value, size, align);
		return;
	}

	rv_address(isel, &inst->a[0], inst->offset, &base, &disp, &slot);
	rv_emit2(isel, rv_store_opcode(size), rv_memory(base, disp, slot, size), rv_reg_operand(value));
}

/* Lowers a block copy inline or as a call to memcpy. */
static void
rv_lower_memcpy(
	struct rv_isel *isel,
	const struct ir_operand *dst,
	const struct ir_operand *src,
	uint64_t size,
	unsigned align)
{
	struct cg_operand destination;
	struct cg_operand source;

	destination = rv_object_address(isel, dst, 0, size);
	source = rv_object_address(isel, src, 0, size);
	rv_copy_memory(isel, &destination, &source, size, align);
}

/* Lowers a block fill inline or as a call to memset. */
static void
rv_lower_memset(
	struct rv_isel *isel,
	const struct ir_operand *dst,
	const struct ir_operand *byte,
	uint64_t size,
	unsigned align)
{
	struct cg_operand destination;
	cg_reg value;
	cg_reg pattern;
	cg_reg ones;
	cg_reg destination_address;
	cg_reg length;
	uint64_t byte_value;

	destination = rv_object_address(isel, dst, 0, size);

	/* A large fill is done by the library. */
	if (size > RV_INLINE_BLOCK_LIMIT) {
		value = rv_value(isel, byte, IR_I32);
		destination_address = rv_memory_address(isel, &destination);
		length = rv_new_register(isel, RV_CLASS_GPR);
		rv_move_constant(isel, length, (int64_t)size);
		rv_lower_runtime_call(isel, "memset", destination_address, value, length, IR_I32);
		return;
	}

	pattern = rv_new_register(isel, RV_CLASS_GPR);

	/* A constant byte is repeated into all eight bytes of a register at compile time. */
	if (byte->kind == IR_OPD_IMM) {
		byte_value = byte->u.imm & 0xffU;
		rv_move_constant(isel, pattern, (int64_t)(byte_value * RV_BYTE_ONES));
		rv_fill_memory(isel, &destination, pattern, size, align);
		return;
	}

	/* A byte in a register is repeated by multiplying it by 0x0101010101010101. */
	value = rv_value(isel, byte, IR_I32);
	ones = rv_new_register(isel, RV_CLASS_GPR);
	rv_emit_rri(isel, RV_ANDI, pattern, value, 255);
	rv_move_constant(isel, ones, (int64_t)RV_BYTE_ONES);
	rv_emit_rrr(isel, RV_MUL, pattern, pattern, ones);
	rv_fill_memory(isel, &destination, pattern, size, align);
}

/* Lowers a stack allocation. */
static void
rv_lower_alloca(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg size;
	cg_reg rounded;

	/* The stack is kept 16-byte aligned, which is as much as this lowering can give. */
	if (inst->align > 16)
		zc_error(isel->diag, &inst->loc, "%s: an alloca aligned to more than 16 bytes is not supported", isel->out->name);

	/* Rounds the size up to a multiple of 16. */
	size = rv_value(isel, &inst->a[0], IR_I64);
	rounded = rv_new_register(isel, RV_CLASS_GPR);
	rv_emit_rri(isel, RV_ADDI, rounded, size, 15);
	rv_emit_rri(isel, RV_ANDI, rounded, rounded, -16);

	/* Moves the stack pointer down; the block is at the bottom of what is left, above the outgoing arguments. */
	rv_emit1(isel, RV_SUB_SP, rv_reg_operand(rounded));
	rv_emit1(isel, RV_ALLOCA_ADDR, rv_reg_operand(isel->vreg_map[inst->result]));

	/* The slots stay reachable from the frame pointer while the stack pointer moves. */
	isel->out->needs_frame_pointer = 1;
}

/* Loads one part of an object aligned to align into a register: a floating part by a floating load, any other in pieces that stay inside the object. */
static void
rv_load_part(
	struct rv_isel *isel,
	cg_reg dst,
	const struct rv_part *part,
	const struct cg_operand *object,
	unsigned align)
{
	struct cg_operand source;
	cg_reg bits;

	source = rv_memory_at(object, (int64_t)part->value_offset, part->size);
	align = rv_offset_align(align, part->value_offset);

	/* A floating part is a double or a float; one its alignment does not cover is put together in an integer register and moved over. */
	if (part->is_float) {
		if (align < part->size) {
			bits = rv_new_register(isel, RV_CLASS_GPR);
			rv_load_pieces(isel, bits, &source, part->size, align);
			if (part->size == 8)
				rv_emit_rr(isel, RV_FMV_D_X, dst, bits);
			else
				rv_emit_rr(isel, RV_FMV_W_X, dst, bits);
			return;
		}

		if (part->size == 8)
			rv_emit2(isel, RV_FLD, rv_reg_operand(dst), source);
		else
			rv_emit2(isel, RV_FLW, rv_reg_operand(dst), source);
		return;
	}

	rv_load_pieces(isel, dst, &source, part->size, align);
}

/* Stores one part held in a register into an object aligned to align, writing only the bytes that belong to it. */
static void
rv_store_part(
	struct rv_isel *isel,
	const struct cg_operand *object,
	const struct rv_part *part,
	cg_reg src,
	unsigned align)
{
	struct cg_operand destination;
	cg_reg bits;

	destination = rv_memory_at(object, (int64_t)part->value_offset, part->size);
	align = rv_offset_align(align, part->value_offset);

	/* A floating part is a double or a float; one its alignment does not cover is moved to an integer register and written in pieces. */
	if (part->is_float) {
		if (align < part->size) {
			bits = rv_new_register(isel, RV_CLASS_GPR);
			if (part->size == 8)
				rv_emit_rr(isel, RV_FMV_X_D, bits, src);
			else
				rv_emit_rr(isel, RV_FMV_X_W, bits, src);
			rv_store_pieces(isel, &destination, bits, part->size, align);
			return;
		}

		if (part->size == 8)
			rv_emit2(isel, RV_FSD, destination, rv_reg_operand(src));
		else
			rv_emit2(isel, RV_FSW, destination, rv_reg_operand(src));
		return;
	}

	rv_store_pieces(isel, &destination, src, part->size, align);
}

/* Returns the alignment of the address offset bytes past an address aligned to align. */
static unsigned
rv_offset_align(
	unsigned align,
	uint64_t offset)
{
	/* An unknown alignment is a byte. */
	if (align == 0)
		align = 1;

	/* Halves the alignment until it divides the offset. */
	while (align > 1 && (offset & (uint64_t)(align - 1)) != 0)
		align >>= 1;

	/* Succeeded: the alignment of the moved address. */
	return align;
}

/* Returns the load instruction that reads size bytes and extends them with zeros. */
static uint32_t
rv_load_zero_opcode(
	unsigned size)
{
	if (size == 1)
		return RV_LBU;

	if (size == 2)
		return RV_LHU;

	if (size == 4)
		return RV_LWU;

	if (size != 8)
		zc_internal_error(__FILE__, __LINE__, "load of a size that is no power of two up to eight");

	return RV_LD;
}

/* Loads a value of size bytes from memory aligned to align, zero-extended, in pieces no wider than the alignment that do not read past it. */
void
rv_load_pieces(
	struct rv_isel *isel,
	cg_reg dst,
	const struct cg_operand *memory,
	unsigned size,
	unsigned align)
{
	cg_reg piece_reg;
	unsigned offset;
	unsigned piece;

	/* The first piece goes to dst; each later one is shifted into place and or-ed in. */
	offset = 0;
	while (offset < size) {
		piece = rv_piece_size(size - offset, align);
		piece_reg = dst;
		if (offset != 0)
			piece_reg = rv_new_register(isel, RV_CLASS_GPR);

		rv_emit2(isel, rv_load_zero_opcode(piece), rv_reg_operand(piece_reg), rv_memory_at(memory, (int64_t)offset, piece));
		if (offset != 0) {
			rv_emit_rri(isel, RV_SLLI, piece_reg, piece_reg, (int64_t)offset * 8);
			rv_emit_rrr(isel, RV_OR, dst, dst, piece_reg);
		}

		offset += piece;
	}
}

/* Stores the low size bytes of a register to memory aligned to align, in pieces no wider than the alignment that do not write past them. */
void
rv_store_pieces(
	struct rv_isel *isel,
	const struct cg_operand *memory,
	cg_reg src,
	unsigned size,
	unsigned align)
{
	cg_reg shifted;
	unsigned offset;
	unsigned piece;

	/* Each piece is shifted down to the low end of a register and stored; the zero register is stored as it is. */
	offset = 0;
	while (offset < size) {
		piece = rv_piece_size(size - offset, align);
		shifted = src;
		if (offset != 0 && src != RV_ZERO) {
			shifted = rv_new_register(isel, RV_CLASS_GPR);
			rv_emit_rri(isel, RV_SRLI, shifted, src, (int64_t)offset * 8);
		}

		rv_emit2(isel, rv_store_opcode(piece), rv_memory_at(memory, (int64_t)offset, piece), rv_reg_operand(shifted));
		offset += piece;
	}
}

/* Returns the mask of result registers a return reads: bit 0 a0, 1 a1, 2 fa0, 3 fa1. */
static uint32_t
rv_return_mask(
	const struct rv_arg_loc *loc)
{
	uint32_t mask;
	unsigned number;

	/* Adds the bit of each register a part comes back in. */
	mask = 0;
	for (number = 0;
	     number < loc->part_count;
	     number++) {
		if (loc->parts[number].reg == RV_X10)
			mask |= 1U;
		else if (loc->parts[number].reg == RV_X11)
			mask |= 2U;
		else if (loc->parts[number].reg == RV_F10)
			mask |= 4U;
		else if (loc->parts[number].reg == RV_F11)
			mask |= 8U;
	}

	/* Succeeded: the mask. */
	return mask;
}

/* Stores the part of one argument that the calling convention puts on the stack, at its place in the outgoing area. */
static void
rv_place_stack_part(
	struct rv_isel *isel,
	const struct rv_call_request *request,
	unsigned number,
	const struct rv_arg_loc *loc,
	unsigned part_number,
	cg_reg pointer)
{
	const struct rv_part *part;
	const struct cg_operand *value;
	enum ir_type type;
	struct cg_operand destination;
	struct cg_operand source;
	unsigned align;

	part = &loc->parts[part_number];
	value = &request->values[number];
	type = request->types[number];

	/* The outgoing area is addressed from the stack pointer. */
	destination = cg_opd_mem(RV_SP, CG_REG_NONE, 1, (int64_t)part->stack_offset, 8);
	rv_settle_memory(isel, &destination, 8);

	/* The address of a copy is one word. */
	if (loc->by_reference) {
		rv_emit2(isel, RV_SD, destination, rv_reg_operand(pointer));
		return;
	}

	/* An aggregate and a long double are copied word by word out of the object. */
	if (type == IR_BLK || type == IR_F128) {
		align = 8;
		if (type == IR_BLK) {
			align = rv_offset_align(request->aggs[number]->align, part->value_offset);
			if (align > 8)
				align = 8;
		}

		source = rv_memory_at(value, (int64_t)part->value_offset, part->size);
		destination.size = part->size;
		rv_copy_memory(isel, &destination, &source, part->size, align);
		return;
	}

	/* A floating value that is not in a floating register is stored as it is; an integer fills the whole slot, extended as the registers are. */
	if (type == IR_F32) {
		destination.size = 4;
		rv_emit2(isel, RV_FSW, destination, *value);
		return;
	}

	if (type == IR_F64) {
		rv_emit2(isel, RV_FSD, destination, *value);
		return;
	}

	rv_emit2(isel, RV_SD, destination, *value);
}

/* Puts the part of one argument that the calling convention puts in a register into it. */
static void
rv_place_register_part(
	struct rv_isel *isel,
	const struct rv_call_request *request,
	unsigned number,
	const struct rv_arg_loc *loc,
	unsigned part_number,
	cg_reg pointer)
{
	const struct rv_part *part;
	const struct cg_operand *value;
	enum ir_type type;
	unsigned align;

	part = &loc->parts[part_number];
	value = &request->values[number];
	type = request->types[number];

	/* The address of a copy is one word. */
	if (loc->by_reference) {
		rv_emit_rr(isel, RV_MV, part->reg, pointer);
		return;
	}

	/* An aggregate and a long double are loaded word by word out of the object. */
	if (type == IR_BLK || type == IR_F128) {
		align = 8;
		if (type == IR_BLK)
			align = request->aggs[number]->align;

		rv_load_part(isel, part->reg, part, value, align);
		return;
	}

	/* A floating value goes to its floating register, or as bits to an integer register. */
	if (type == IR_F32 || type == IR_F64) {
		if (part->is_float) {
			if (type == IR_F32)
				rv_emit_rr(isel, RV_FMV_S, part->reg, value->u.reg);
			else
				rv_emit_rr(isel, RV_FMV_D, part->reg, value->u.reg);
		} else {
			if (type == IR_F32)
				rv_emit_rr(isel, RV_FMV_X_W, part->reg, value->u.reg);
			else
				rv_emit_rr(isel, RV_FMV_X_D, part->reg, value->u.reg);
		}

		return;
	}

	/* An integer is moved as it is: it is already in the form the convention wants. */
	rv_emit_rr(isel, RV_MV, part->reg, value->u.reg);
}

/* Takes the result of a call from the registers it comes back in. */
static void
rv_take_call_result(
	struct rv_isel *isel,
	const struct rv_call_request *request,
	const struct rv_call_layout *layout)
{
	const struct rv_arg_loc *loc;
	struct cg_operand object;
	unsigned part_number;

	loc = &layout->ret;

	/* Nothing comes back from a void function. */
	if (request->ret_type == IR_VOID)
		return;

	/* An aggregate is stored where the caller wants it; one that came by reference was written there by the callee. */
	if (request->ret_type == IR_BLK) {
		if (loc->hidden_result)
			return;

		for (part_number = 0;
		     part_number < loc->part_count;
		     part_number++)
			rv_store_part(isel, &request->result_memory, &loc->parts[part_number], loc->parts[part_number].reg, request->ret_agg->align);
		return;
	}

	/* A long double comes back as two words in a0 and a1. */
	if (request->ret_type == IR_F128) {
		if (request->result_slot < 0)
			return;

		object = cg_opd_slot((uint32_t)request->result_slot, 0, 16);
		for (part_number = 0;
		     part_number < loc->part_count;
		     part_number++)
			rv_store_part(isel, &object, &loc->parts[part_number], loc->parts[part_number].reg, 8);
		return;
	}

	/* A scalar is copied out of its register. */
	if (request->result == CG_REG_NONE)
		return;

	if (request->ret_type == IR_F32) {
		rv_emit_rr(isel, RV_FMV_S, request->result, loc->parts[0].reg);
		return;
	}

	if (request->ret_type == IR_F64) {
		rv_emit_rr(isel, RV_FMV_D, request->result, loc->parts[0].reg);
		return;
	}

	/* A narrow integer is put into the canonical form: the callee extended it by the sign of its C type. */
	rv_emit_rr(isel, RV_MV, request->result, loc->parts[0].reg);
	if (request->ret_type == IR_I8 || request->ret_type == IR_I16)
		rv_canonicalize(isel, request->result, request->ret_type);
}

/* Lowers one call: arguments, the call instruction and the result. */
void
rv_emit_call(
	struct rv_isel *isel,
	const struct rv_call_request *request)
{
	struct rv_call_layout layout;
	const struct rv_arg_loc *loc;
	struct cg_inst *call;
	struct cg_operand copy;
	struct cg_operand source;
	cg_reg *pointers;
	cg_reg hidden_address;
	uint32_t slot;
	unsigned number;
	unsigned part_number;
	unsigned align;
	uint64_t packed;

	/* Places the arguments and the result by the calling convention. */
	rv_layout_call(request->arg_count, request->types, request->aggs, request->fixed_count, request->ret_type, request->ret_agg, isel->arena, &layout);
	if (layout.stack_bytes > isel->max_call_stack)
		isel->max_call_stack = layout.stack_bytes;

	/* The address of a result in memory is made before the argument registers are busy. */
	hidden_address = CG_REG_NONE;
	if (layout.ret.hidden_result)
		hidden_address = rv_memory_address(isel, &request->result_memory);

	/* An aggregate that travels by reference is copied first, since the callee may change what it points to; the copy may call memcpy. */
	pointers = zc_arena_alloc(isel->arena, ((size_t)request->arg_count + 1) * sizeof(cg_reg), sizeof(cg_reg));
	for (number = 0;
	     number < request->arg_count;
	     number++) {
		pointers[number] = CG_REG_NONE;
		if (!layout.args[number].by_reference)
			continue;

		/* The copy is aligned as its layout asks, from 8 up to the 16 the stack keeps. */
		align = request->aggs[number]->abi_align;
		if (align < 8)
			align = 8;

		if (align > 16)
			align = 16;

		slot = cg_slot_new(isel->out, request->aggs[number]->size, align);
		copy = cg_opd_slot(slot, 0, 8);
		source = request->values[number];
		rv_copy_memory(isel, &copy, &source, request->aggs[number]->size, request->aggs[number]->align);
		pointers[number] = rv_new_register(isel, RV_CLASS_GPR);
		rv_emit2(isel, RV_SLOTADDR, rv_reg_operand(pointers[number]), cg_opd_slot(slot, 0, 8));
	}

	/* The parts on the stack are stored first. */
	for (number = 0;
	     number < request->arg_count;
	     number++) {
		loc = &layout.args[number];
		for (part_number = 0;
		     part_number < loc->part_count;
		     part_number++) {
			if (loc->parts[part_number].reg == CG_REG_NONE)
				rv_place_stack_part(isel, request, number, loc, part_number, pointers[number]);
		}
	}

	/* The result's address is the first argument, in a0. */
	if (hidden_address != CG_REG_NONE)
		rv_emit_rr(isel, RV_MV, RV_A0, hidden_address);

	/* Then the parts in registers. */
	for (number = 0;
	     number < request->arg_count;
	     number++) {
		loc = &layout.args[number];
		for (part_number = 0;
		     part_number < loc->part_count;
		     part_number++) {
			if (loc->parts[part_number].reg != CG_REG_NONE)
				rv_place_register_part(isel, request, number, loc, part_number, pointers[number]);
		}
	}

	/* The call reads the argument registers named in its packed operand. */
	packed = (uint64_t)layout.gp_used;
	packed |= (uint64_t)layout.fp_used << 4;
	packed |= layout.stack_bytes << 8;
	if (request->callee.kind == CG_OPD_SYM) {
		call = rv_append(isel, RV_CALL, 2);
		call->op[0] = request->callee;
	} else {
		call = rv_append(isel, RV_CALLR, 2);
		call->op[0] = request->callee;
	}

	call->op[1] = rv_imm_operand((int64_t)packed);
	isel->out->has_calls = 1;

	/* Takes the result from where it comes back. */
	rv_take_call_result(isel, request, &layout);
}

/* Calls a function of the target's runtime (memcpy, memset) with three registers and no result. */
static void
rv_lower_runtime_call(
	struct rv_isel *isel,
	const char *name,
	cg_reg first,
	cg_reg second,
	cg_reg third,
	enum ir_type second_type)
{
	struct rv_call_request request;
	enum ir_type types[3];
	const struct ir_agg *aggs[3];
	struct cg_operand values[3];
	uint32_t symbol;

	/* The three values are the arguments, each a full register. */
	types[0] = IR_I64;
	types[1] = second_type;
	types[2] = IR_I64;
	aggs[0] = NULL;
	aggs[1] = NULL;
	aggs[2] = NULL;
	values[0] = rv_reg_operand(first);
	values[1] = rv_reg_operand(second);
	values[2] = rv_reg_operand(third);

	/* Finds the function the module was started with. */
	symbol = ir_module_runtime_symbol(isel->module, name);

	/* Describes the call and lowers it like any other. */
	memset(&request, 0, sizeof(request));
	request.callee = cg_opd_sym(symbol + 1, 0, CG_REF_CALL);
	request.arg_count = 3;
	request.types = types;
	request.aggs = (const struct ir_agg *const *)aggs;
	request.values = values;
	request.ret_type = IR_VOID;
	request.result = CG_REG_NONE;
	request.result_slot = -1;
	request.result_memory = cg_opd_none();
	rv_emit_call(isel, &request);
}

/* Lowers a call by the calling convention. */
static void
rv_lower_call(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_call *call;
	const struct ir_call_arg *arg;
	struct rv_call_request request;
	enum ir_type *types;
	const struct ir_agg **aggs;
	struct cg_operand *values;
	cg_reg reg;
	unsigned count;
	unsigned number;

	call = inst->call;
	count = call->arg_count;

	/* The arrays the common lowering reads, one entry per argument. */
	types = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(enum ir_type), sizeof(enum ir_type));
	aggs = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(const struct ir_agg *), sizeof(const struct ir_agg *));
	values = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(struct cg_operand), sizeof(void *));

	/* Evaluates every argument before any register is set, so that no computation sits among the register moves. */
	for (number = 0;
	     number < count;
	     number++) {
		arg = &call->args[number];
		types[number] = arg->type;
		aggs[number] = arg->agg;
		if (arg->type == IR_BLK) {
			values[number] = rv_object_address(isel, &arg->value, 0, arg->agg->size);
		} else if (arg->type == IR_F128) {
			values[number] = cg_opd_slot((uint32_t)isel->f128_slot[arg->value.u.vreg], 0, 16);
		} else if ((arg->type == IR_I8 || arg->type == IR_I16) && arg->ext == IR_EXT_ZERO) {
			/* A narrow unsigned value goes out zero-extended. */
			reg = rv_zero_extended(isel, &arg->value, arg->type);
			values[number] = rv_reg_operand(reg);
		} else {
			reg = rv_value(isel, &arg->value, arg->type);
			values[number] = rv_reg_operand(reg);
		}
	}

	/* Describes the call. */
	memset(&request, 0, sizeof(request));
	if (call->callee.kind == IR_OPD_GLOBAL) {
		request.callee = cg_opd_sym(call->callee.u.global.symbol + 1, 0, CG_REF_CALL);
	} else {
		reg = rv_value(isel, &call->callee, IR_I64);
		request.callee = rv_reg_operand(reg);
	}

	request.fixed_count = NULL;
	if (call->variadic)
		request.fixed_count = &call->fixed_count;

	request.arg_count = count;
	request.types = types;
	request.aggs = (const struct ir_agg *const *)aggs;
	request.values = values;
	request.ret_type = call->ret_type;
	request.ret_agg = call->ret_agg;
	request.result = CG_REG_NONE;
	request.result_slot = -1;
	request.result_memory = cg_opd_none();

	/* Says where the result goes. */
	if (call->ret_type == IR_BLK) {
		request.result_memory = rv_object_address(isel, &call->ret_address, 0, call->ret_agg->size);
	} else if (call->ret_type == IR_F128) {
		if (inst->result != 0 && isel->use_count[inst->result] != 0)
			request.result_slot = isel->f128_slot[inst->result];
	} else if (call->ret_type != IR_VOID) {
		if (inst->result != 0)
			request.result = isel->vreg_map[inst->result];
	}

	rv_emit_call(isel, &request);
}

/* Lowers a return by the calling convention. */
static void
rv_lower_return(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_agg *agg;
	const struct rv_arg_loc *loc;
	struct cg_operand object;
	struct cg_operand destination;
	enum ir_type type;
	enum ir_ext ext;
	cg_reg value;
	unsigned size;
	unsigned part_number;
	uint32_t mask;
	int64_t constant;

	type = isel->func->ret_type;
	mask = 0;
	loc = &isel->params.ret;

	if (type == IR_VOID) {
		/* Nothing is returned. */
	} else if (type == IR_BLK) {
		/* An aggregate is returned by its address, to be moved to where the convention wants it. */
		agg = isel->func->ret_agg;
		object = rv_object_address(isel, &inst->a[0], 0, agg->size);
		if (loc->hidden_result) {
			/* The caller's buffer gets the bytes. */
			destination = rv_memory(isel->hidden_result, 0, -1, 8);
			rv_copy_memory(isel, &destination, &object, agg->size, agg->align);
		} else {
			/* The parts go to a0, a1, fa0 and fa1 by their class. */
			for (part_number = 0;
			     part_number < loc->part_count;
			     part_number++)
				rv_load_part(isel, loc->parts[part_number].reg, &loc->parts[part_number], &object, agg->align);

			mask = rv_return_mask(loc);
		}
	} else if (type == IR_F128) {
		/* A long double comes back as two words in a0 and a1. */
		object = cg_opd_slot((uint32_t)isel->f128_slot[inst->a[0].u.vreg], 0, 16);
		for (part_number = 0;
		     part_number < loc->part_count;
		     part_number++)
			rv_load_part(isel, loc->parts[part_number].reg, &loc->parts[part_number], &object, 8);

		mask = rv_return_mask(loc);
	} else if (type == IR_F32 || type == IR_F64) {
		value = rv_value(isel, &inst->a[0], type);
		if (type == IR_F32)
			rv_emit_rr(isel, RV_FMV_S, loc->parts[0].reg, value);
		else
			rv_emit_rr(isel, RV_FMV_D, loc->parts[0].reg, value);

		mask = rv_return_mask(loc);
	} else {
		/* An integer goes to a0; a narrow one is extended by the sign of the C type. */
		size = ir_type_size(type);
		ext = isel->func->ret_ext;
		mask = 1;
		if (inst->a[0].kind == IR_OPD_IMM) {
			constant = rv_sign_extend(inst->a[0].u.imm, size);
			if (size < 4 && ext == IR_EXT_ZERO)
				constant = (int64_t)(inst->a[0].u.imm & (((uint64_t)1 << (size * 8)) - 1));

			rv_move_constant(isel, RV_A0, constant);
		} else {
			if (size < 4 && ext == IR_EXT_ZERO)
				value = rv_zero_extended(isel, &inst->a[0], type);
			else
				value = rv_value(isel, &inst->a[0], type);

			rv_emit_rr(isel, RV_MV, RV_A0, value);
		}
	}

	/* The return reads the registers the result is in. */
	rv_emit1(isel, RV_RET, rv_imm_operand((int64_t)mask));
}

/* Lowers an unconditional or conditional branch. */
static void
rv_lower_branch(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_inst *branch;
	cg_reg condition;
	uint32_t target;
	uint64_t bits;

	/* An unreachable block ends in a jump to itself, since a block needs a terminator. */
	if (inst->op == IR_UNREACHABLE) {
		if ((inst->flags & IR_FLAG_TRAP) != 0)
			rv_append(isel, RV_TRAP, 0);

		rv_emit1(isel, RV_J, cg_opd_block(isel->current));
		return;
	}

	/* A jump goes to the block of its target. */
	if (inst->op == IR_BR) {
		rv_emit1(isel, RV_J, cg_opd_block(rv_ir_block(isel, inst->a[0].u.block)));
		return;
	}

	/* A branch on a constant goes one way. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		bits = inst->a[0].u.imm & 0xffffffffU;
		target = inst->a[2].u.block;
		if (bits != 0)
			target = inst->a[1].u.block;

		rv_emit1(isel, RV_J, cg_opd_block(rv_ir_block(isel, target)));
		return;
	}

	/* A branch on a value jumps to the true block when it is not zero. */
	condition = rv_value(isel, &inst->a[0], IR_I32);
	branch = rv_append(isel, RV_BCC, 4);
	branch->op[0] = rv_imm_operand(RV_CC_NE);
	branch->op[1] = rv_reg_operand(condition);
	branch->op[2] = rv_reg_operand(RV_ZERO);
	branch->op[3] = cg_opd_block(rv_ir_block(isel, inst->a[1].u.block));
	rv_emit1(isel, RV_J, cg_opd_block(rv_ir_block(isel, inst->a[2].u.block)));
}

/* Lowers a switch as a jump table or a compare chain. */
static void
rv_lower_switch(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_switch *table;
	cg_reg value;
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

		rv_emit1(isel, RV_J, cg_opd_block(rv_ir_block(isel, target)));
		return;
	}

	value = rv_value(isel, &inst->a[0], inst->type);

	/* Many cases that are close together are a table indexed by the value. */
	if (table->case_count >= 4) {
		span = table->cases[table->case_count - 1].value - table->cases[0].value;
		if (span < RV_JUMP_TABLE_LIMIT && span + 1 <= 3 * (uint64_t)table->case_count) {
			rv_lower_switch_table(isel, inst, value);
			return;
		}
	}

	rv_lower_switch_chain(isel, inst, value);
}

/* Lowers a switch as a jump table: the value is made an index, a range check sends the rest to the default. */
static void
rv_lower_switch_table(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	cg_reg value)
{
	const struct ir_switch *table;
	struct cg_inst *branch;
	struct cg_inst *jump;
	cg_reg index;
	cg_reg minimum;
	cg_reg limit;
	uint32_t table_block;
	uint64_t first;
	uint64_t span;
	uint64_t wanted;
	uint32_t target;
	unsigned size;
	unsigned shift;
	unsigned table_number;
	unsigned case_number;
	uint64_t entry;
	int64_t negative_first;

	table = inst->switch_table;
	size = ir_type_size(inst->type);
	first = table->cases[0].value;
	span = table->cases[table->case_count - 1].value - first;

	/* The value is zero-extended to 64 bits, so that every value below the first case is far above the last. */
	index = rv_new_register(isel, RV_CLASS_GPR);
	if (size == 8) {
		rv_emit_rr(isel, RV_MV, index, value);
	} else if (size == 1) {
		rv_emit_rri(isel, RV_ANDI, index, value, 255);
	} else {
		shift = 64 - size * 8;
		rv_emit_rri(isel, RV_SLLI, index, value, (int64_t)shift);
		rv_emit_rri(isel, RV_SRLI, index, index, (int64_t)shift);
	}

	/* The first case becomes index 0. */
	if (first != 0) {
		negative_first = (int64_t)((uint64_t)0 - first);
		if (rv_fits_imm12(negative_first)) {
			rv_emit_rri(isel, RV_ADDI, index, index, negative_first);
		} else {
			minimum = rv_new_register(isel, RV_CLASS_GPR);
			rv_move_constant(isel, minimum, (int64_t)first);
			rv_emit_rrr(isel, RV_SUB, index, index, minimum);
		}
	}

	/* An index above the last case goes to the default; the table is in a block of its own. */
	table_block = rv_new_block(isel);
	limit = rv_new_register(isel, RV_CLASS_GPR);
	rv_move_constant(isel, limit, (int64_t)span);
	branch = rv_append(isel, RV_BCC, 4);
	branch->op[0] = rv_imm_operand(RV_CC_LTU);
	branch->op[1] = rv_reg_operand(limit);
	branch->op[2] = rv_reg_operand(index);
	branch->op[3] = cg_opd_block(rv_ir_block(isel, table->default_block));
	rv_emit1(isel, RV_J, cg_opd_block(table_block));

	/* The table block jumps through the table, which has one entry for every value from the first to the last case; the address of the table is made in t4. */
	isel->current = table_block;
	table_number = isel->jump_table_count;
	isel->jump_table_count++;
	jump = rv_append(isel, RV_JMP_TABLE, 3);
	jump->op[0] = rv_reg_operand(index);
	jump->op[1] = rv_reg_operand(RV_T4);
	jump->op[2] = rv_imm_operand((int64_t)table_number);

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

		rv_emit1(isel, RV_JT_TARGET, cg_opd_block(rv_ir_block(isel, target)));
	}
}

/* Lowers a switch as a chain of compares, each in a block of its own, ending in a jump to the default. */
static void
rv_lower_switch_chain(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	cg_reg value)
{
	const struct ir_switch *table;
	struct cg_inst *branch;
	cg_reg constant;
	int64_t case_value;
	unsigned size;
	unsigned number;
	uint32_t next_block;

	table = inst->switch_table;
	size = ir_type_size(inst->type);

	/* Compares the value with each case value in turn; a zero is the zero register. */
	for (number = 0;
	     number < table->case_count;
	     number++) {
		case_value = rv_sign_extend(table->cases[number].value, size);
		constant = RV_ZERO;
		if (case_value != 0) {
			constant = rv_new_register(isel, RV_CLASS_GPR);
			rv_move_constant(isel, constant, case_value);
		}

		branch = rv_append(isel, RV_BCC, 4);
		branch->op[0] = rv_imm_operand(RV_CC_EQ);
		branch->op[1] = rv_reg_operand(value);
		branch->op[2] = rv_reg_operand(constant);
		branch->op[3] = cg_opd_block(rv_ir_block(isel, table->cases[number].block));

		/* A mismatch goes on to the next compare, which sits in a new block. */
		if (number + 1 < table->case_count) {
			next_block = rv_new_block(isel);
			rv_emit1(isel, RV_J, cg_opd_block(next_block));
			isel->current = next_block;
		}
	}

	/* No case matched. */
	rv_emit1(isel, RV_J, cg_opd_block(rv_ir_block(isel, table->default_block)));
}

/* Returns where the named stack arguments of this function end, as an offset from the first stack argument. */
static uint64_t
rv_named_stack_end(
	const struct rv_isel *isel)
{
	const struct rv_arg_loc *loc;
	uint64_t end;
	uint64_t argument_end;
	unsigned number;
	unsigned part_number;

	/* The unnamed arguments follow the last named one that is on the stack. */
	end = 0;
	for (number = 0;
	     number < isel->params.arg_count;
	     number++) {
		loc = &isel->params.args[number];
		if (loc->stack_size == 0)
			continue;

		/* The stack words of an argument follow one another from its first part that has no register. */
		for (part_number = 0;
		     part_number < loc->part_count;
		     part_number++) {
			if (loc->parts[part_number].reg != CG_REG_NONE)
				continue;

			argument_end = loc->parts[part_number].stack_offset + loc->stack_size;
			if (argument_end > end)
				end = argument_end;
			break;
		}
	}

	/* Succeeded: the end of the named stack arguments. */
	return end;
}

/* Lowers va_start: the list starts after the registers the named arguments use. */
static void
rv_lower_vastart(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand list;
	cg_reg first;

	/* A function that does not take "..." has no save area to start. */
	if (isel->save_mark_slot < 0) {
		zc_error(isel->diag, &inst->loc, "%s: va_start in a function that is not variadic", isel->out->name);
		return;
	}

	list = rv_object_address(isel, &inst->a[0], 0, RV_VA_LIST_SIZE);

	/* The first unnamed argument is in the save area when a register is left for it, and otherwise past the named arguments on the stack. */
	first = rv_new_register(isel, RV_CLASS_GPR);
	if (isel->params.gp_used < 8)
		rv_emit2(isel, RV_SLOTADDR, rv_reg_operand(first), cg_opd_slot((uint32_t)isel->save_mark_slot, 8 * (int64_t)isel->params.gp_used, 8));
	else
		rv_add_immediate(isel, first, RV_S0, (int64_t)rv_named_stack_end(isel));

	rv_emit2(isel, RV_SD, rv_memory_at(&list, 0, 8), rv_reg_operand(first));
}

/* Lowers va_arg: the argument is read where the list points, and the list moves past it. */
static void
rv_lower_vaarg(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand list;
	struct cg_operand argument;
	struct cg_operand destination;
	struct cg_operand result_slot;
	cg_reg pointer;
	cg_reg target;
	uint64_t size;
	unsigned align;
	int by_reference;

	/* The list is a pointer into the save area and the stack arguments. */
	list = rv_object_address(isel, &inst->a[0], 0, RV_VA_LIST_SIZE);
	pointer = rv_new_register(isel, RV_CLASS_GPR);
	rv_emit2(isel, RV_LD, rv_reg_operand(pointer), rv_memory_at(&list, 0, 8));

	/* Works out the size and the alignment the argument has in the list. */
	by_reference = 0;
	if (inst->type == IR_BLK) {
		size = inst->agg->size;
		align = inst->agg->abi_align;
		if (size > 16)
			by_reference = 1;
	} else {
		size = ir_type_size(inst->type);
		align = (unsigned)size;
	}

	/* An argument of twice the register width starts at an address that is a multiple of 16. */
	if (!by_reference && align > 8) {
		rv_emit_rri(isel, RV_ADDI, pointer, pointer, 15);
		rv_emit_rri(isel, RV_ANDI, pointer, pointer, -16);
	}

	/* A large aggregate is in the list as a pointer to a copy; the list moves past the pointer. */
	target = pointer;
	if (by_reference) {
		target = rv_new_register(isel, RV_CLASS_GPR);
		rv_emit2(isel, RV_LD, rv_reg_operand(target), rv_memory(pointer, 0, -1, 8));
		rv_emit_rri(isel, RV_ADDI, pointer, pointer, 8);
		size = inst->agg->size;
	}

	/* Reads the argument where the target points. */
	argument = cg_opd_mem(target, CG_REG_NONE, 1, 0, (unsigned)size);
	if (inst->type == IR_BLK) {
		destination = rv_object_address(isel, &inst->a[1], 0, size);
		align = inst->agg->align;
		if (align > 8)
			align = 8;

		rv_copy_memory(isel, &destination, &argument, size, align);
	} else if (inst->type == IR_F128) {
		result_slot = cg_opd_slot((uint32_t)isel->f128_slot[inst->result], 0, 16);
		rv_copy_memory(isel, &result_slot, &argument, 16, 8);
	} else if (inst->type == IR_F32) {
		rv_emit2(isel, RV_FLW, rv_reg_operand(isel->vreg_map[inst->result]), argument);
	} else if (inst->type == IR_F64) {
		rv_emit2(isel, RV_FLD, rv_reg_operand(isel->vreg_map[inst->result]), argument);
	} else {
		rv_emit2(isel, rv_load_opcode((unsigned)size), rv_reg_operand(isel->vreg_map[inst->result]), argument);
	}

	/* The list moves past an argument that is in it, a multiple of 8 bytes. */
	if (!by_reference)
		rv_emit_rri(isel, RV_ADDI, pointer, pointer, (int64_t)cg_align_up(size, 8));

	rv_emit2(isel, RV_SD, rv_memory_at(&list, 0, 8), rv_reg_operand(pointer));
}

/* Fills the implicit-use tables of calls and returns once. */
static void
rv_init_call_tables(void)
{
	unsigned general_count;
	unsigned float_count;
	unsigned mask;
	unsigned number;
	unsigned count;

	/* The tables hold the same values whoever fills them, so one fill serves the whole run. */
	if (rv_call_tables_ready)
		return;

	/* A call reads the first integer and floating argument registers its arguments use. */
	for (general_count = 0;
	     general_count <= 8;
	     general_count++) {
		for (float_count = 0;
		     float_count <= 8;
		     float_count++) {
			count = 0;
			for (number = 0;
			     number < general_count;
			     number++) {
				rv_call_uses[general_count][float_count][count] = rv_gp_argument_registers[number];
				count++;
			}

			for (number = 0;
			     number < float_count;
			     number++) {
				rv_call_uses[general_count][float_count][count] = rv_fp_argument_registers[number];
				count++;
			}

			rv_call_uses[general_count][float_count][count] = CG_REG_NONE;
		}
	}

	/* A return reads the result registers its mask names. */
	for (mask = 0;
	     mask < 16;
	     mask++) {
		count = 0;
		if ((mask & 1U) != 0)
			rv_return_uses[mask][count++] = RV_X10;

		if ((mask & 2U) != 0)
			rv_return_uses[mask][count++] = RV_X11;

		if ((mask & 4U) != 0)
			rv_return_uses[mask][count++] = RV_F10;

		if ((mask & 8U) != 0)
			rv_return_uses[mask][count++] = RV_F11;

		rv_return_uses[mask][count] = CG_REG_NONE;
	}

	rv_call_tables_ready = 1;
}

/* Lowers the save of the stack position: the stack pointer is copied into the result. */
static void
rv_lower_stacksave(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	/* The position is the stack pointer itself. */
	rv_emit1(isel, RV_SP_SAVE, rv_reg_operand(isel->vreg_map[inst->result]));
}

/* Lowers the restore of a stack position: the stack pointer is set back, which frees every block allocated after the save (every function keeps its slots reachable from the frame pointer). */
static void
rv_lower_stackrestore(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg position;

	/* The position is moved into the stack pointer. */
	position = rv_value(isel, &inst->a[0], IR_I64);
	rv_emit1(isel, RV_SP_RESTORE, rv_reg_operand(position));
}

/*
 * Lowers the address of a thread-local symbol by the access model.
 *
 * A module that may go into a shared object calls the thread-local address
 * function (general-dynamic); an executable reaches a symbol it defines by its
 * offset from the thread pointer (local-exec) and any other symbol through its
 * GOT slot (initial-exec).  The offset of the reference is part of the
 * local-exec relocation and is added afterwards in the other two models.
 *
 * Procedure referenced: [RVPSABI] "Thread Local Storage" (the local-exec, initial-exec and
 * general-dynamic code sequences and their relocations).
 */
static void
rv_lower_tls_address(
	struct rv_isel *isel,
	cg_reg result,
	uint32_t symbol,
	int64_t offset)
{
	const struct ir_symbol *definition;

	/* Code that may be shared asks the runtime for the address: the call leaves it in a0. */
	if (isel->module->may_be_shared) {
		rv_emit1(isel, RV_TLS_GD, cg_opd_sym(symbol + 1, 0, CG_REF_TLS_GD));
		rv_emit_rr(isel, RV_MV, result, RV_A0);
		if (offset != 0)
			rv_add_immediate(isel, result, result, offset);

		return;
	}

	/* A symbol this module defines is at a fixed offset from the thread pointer, and the offset of the reference goes into that offset. */
	definition = ir_symbol_at(isel->module, symbol);
	if (definition->defined) {
		rv_emit2(isel, RV_TLS_LE, rv_reg_operand(result), cg_opd_sym(symbol + 1, offset, CG_REF_TLS_LE));
		return;
	}

	/* Any other symbol's offset is read from its GOT slot. */
	rv_emit2(isel, RV_TLS_IE, rv_reg_operand(result), cg_opd_sym(symbol + 1, 0, CG_REF_TLS_IE));
	if (offset != 0)
		rv_add_immediate(isel, result, result, offset);
}

/*
 * Returns the aq and rl bits of an atomic read-modify-write for a memory order.
 *
 * Values referenced: [RVISA] Table "Mappings from C/C++ primitives to RISC-V primitives"
 * (RVWMO AMO Mapping: relaxed none, acquire .aq, release .rl, acq_rel and seq_cst .aqrl);
 * consume is acquire.
 */
static unsigned
rv_atomic_ordering(
	enum ir_memory_order order)
{
	/* Each order sets the bits it needs. */
	switch (order) {
	case IR_ORDER_RELAXED:
		return 0;

	case IR_ORDER_CONSUME:
	case IR_ORDER_ACQUIRE:
		return RV_ATOMIC_AQ;

	case IR_ORDER_RELEASE:
		return RV_ATOMIC_RL;

	default:
		break;
	}

	/* Both acq_rel and seq_cst need both bits. */
	return RV_ATOMIC_AQ | RV_ATOMIC_RL;
}

/* Appends a fence that orders the predecessor set before the successor set (sets of RV_FENCE_R and RV_FENCE_W). */
static void
rv_emit_fence_sets(
	struct rv_isel *isel,
	unsigned predecessor,
	unsigned successor,
	unsigned mode)
{
	int64_t immediate;

	/* The immediate packs the successor, the predecessor and the mode. */
	immediate = (int64_t)(successor | (predecessor << RV_FENCE_PRED_SHIFT) | (mode << RV_FENCE_FM_SHIFT));
	rv_emit1(isel, RV_FENCE, rv_imm_operand(immediate));
}

/*
 * Lowers an atomic load: the load, with the fences the order needs.
 *
 * A byte or a halfword is loaded by its own load, which is atomic when aligned.
 *
 * Values referenced: [RVISA] Table "Mappings from C/C++ primitives to RISC-V primitives"
 * (relaxed: the load; acquire: the load and fence r,rw; seq_cst: fence rw,rw, the load and
 * fence r,rw); consume is acquire.
 */
static void
rv_lower_atomic_load(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg base;
	int64_t disp;
	int32_t slot;
	unsigned size;

	size = ir_type_size(inst->type);

	/* A sequentially consistent load is preceded by a full fence. */
	if (inst->order == IR_ORDER_SEQ_CST)
		rv_emit_fence_sets(isel, RV_FENCE_R | RV_FENCE_W, RV_FENCE_R | RV_FENCE_W, 0);

	/* The load extends the sign, which is the canonical form of the register. */
	rv_address(isel, &inst->a[0], 0, &base, &disp, &slot);
	rv_emit2(isel, rv_load_opcode(size), rv_reg_operand(isel->vreg_map[inst->result]), rv_memory(base, disp, slot, size));

	/* Every order but relaxed keeps later accesses after the load. */
	if (inst->order != IR_ORDER_RELAXED)
		rv_emit_fence_sets(isel, RV_FENCE_R, RV_FENCE_R | RV_FENCE_W, 0);
}

/*
 * Lowers an atomic store: the store, after the fence the order needs.
 *
 * Values referenced: [RVISA] Table "Mappings from C/C++ primitives to RISC-V primitives"
 * (relaxed: the store; release and seq_cst: fence rw,w and the store).
 */
static void
rv_lower_atomic_store(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg base;
	cg_reg value;
	int64_t disp;
	int32_t slot;
	unsigned size;

	size = ir_type_size(inst->type);

	/* Every order but relaxed keeps earlier accesses before the store. */
	value = rv_value(isel, &inst->a[1], inst->type);
	if (inst->order != IR_ORDER_RELAXED)
		rv_emit_fence_sets(isel, RV_FENCE_R | RV_FENCE_W, RV_FENCE_W, 0);

	rv_address(isel, &inst->a[0], 0, &base, &disp, &slot);
	rv_emit2(isel, rv_store_opcode(size), rv_memory(base, disp, slot, size), rv_reg_operand(value));
}

/* Writes the zero extension of the low bits of a narrow value into dest. */
static void
rv_zero_extend_register(
	struct rv_isel *isel,
	cg_reg dest,
	cg_reg source,
	enum ir_type type)
{
	/* A byte is masked; a halfword is shifted to the top of the register and back. */
	if (type == IR_I8) {
		rv_emit_rri(isel, RV_ANDI, dest, source, 255);
		return;
	}

	rv_emit_rri(isel, RV_SLLI, dest, source, 48);
	rv_emit_rri(isel, RV_SRLI, dest, dest, 48);
}

/* Returns a register that holds the shift of the field inside its aligned word: the byte position in the word times eight. */
static cg_reg
rv_field_shift(
	struct rv_isel *isel,
	cg_reg address)
{
	cg_reg shift;

	/* The two low bits of the address are the byte position. */
	shift = rv_new_register(isel, RV_CLASS_GPR);
	rv_emit_rri(isel, RV_ANDI, shift, address, 3);
	rv_emit_rri(isel, RV_SLLI, shift, shift, 3);

	/* Succeeded: the shift. */
	return shift;
}

/*
 * Lowers an atomic read-modify-write of a byte or a halfword.
 *
 * An and, an or and an xor are one AMO on the aligned word with the value placed at the field and the bits outside
 * the field left as the operation keeps them (ones for and, zeros for or and xor).  An add, a subtraction and an
 * exchange cannot be one AMO: they use the loop of the sub-word pseudo-instruction, whose fixed registers are t0
 * (the word), t1 (the address) and t2 (the value), copied in and out here.  The result is the old field, shifted
 * down and put in the canonical form.
 */
static void
rv_lower_subword_rmw(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_inst *pseudo;
	struct cg_inst *amo;
	cg_reg address;
	cg_reg value;
	cg_reg negated;
	cg_reg shift;
	cg_reg word_address;
	cg_reg narrow;
	cg_reg shifted;
	cg_reg complement;
	cg_reg old_word;
	cg_reg result;
	unsigned funct5;
	unsigned ordering;
	unsigned size;

	size = ir_type_size(inst->type);
	ordering = rv_atomic_ordering(inst->order);
	address = rv_value(isel, &inst->a[0], IR_I64);
	value = rv_value(isel, &inst->a[1], inst->type);
	result = isel->vreg_map[inst->result];

	/* An add, a subtraction and an exchange use the loop; a subtraction adds the negated value. */
	if (inst->rmw_op == IR_RMW_XCHG || inst->rmw_op == IR_RMW_ADD || inst->rmw_op == IR_RMW_SUB) {
		funct5 = RV_AMO_ADD;
		if (inst->rmw_op == IR_RMW_XCHG)
			funct5 = RV_AMO_SWAP;

		if (inst->rmw_op == IR_RMW_SUB) {
			negated = rv_new_register(isel, RV_CLASS_GPR);
			rv_emit_rrr(isel, RV_SUB, negated, RV_ZERO, value);
			value = negated;
		}

		/* The shift of the field is made before the copies, so that the fixed registers are held for as short a time as possible. */
		shift = rv_field_shift(isel, address);

		/* The loop works on t0 to t2 and nothing else is in between. */
		rv_emit_rr(isel, RV_MV, RV_X6, address);
		rv_emit_rr(isel, RV_MV, RV_X7, value);
		pseudo = rv_append(isel, RV_ATOMIC_SUBWORD, 4);
		pseudo->op[0] = cg_opd_reg(RV_X5, size);
		pseudo->op[1] = rv_reg_operand(RV_X6);
		pseudo->op[2] = rv_reg_operand(RV_X7);
		pseudo->op[3] = rv_imm_operand((int64_t)(ordering | (funct5 << RV_ATOMIC_FUNCT5_SHIFT)));

		/* The word that was read goes to a register, and the old field is cut out of it. */
		old_word = rv_new_register(isel, RV_CLASS_GPR);
		rv_emit_rr(isel, RV_MV, old_word, RV_X5);
		rv_emit_rrr(isel, RV_SRL, result, old_word, shift);
		rv_canonicalize(isel, result, inst->type);
		return;
	}

	/* An and, an or and an xor are one AMO on the aligned word. */
	shift = rv_field_shift(isel, address);
	word_address = rv_new_register(isel, RV_CLASS_GPR);
	rv_emit_rri(isel, RV_ANDI, word_address, address, -4);
	narrow = rv_new_register(isel, RV_CLASS_GPR);
	shifted = rv_new_register(isel, RV_CLASS_GPR);

	/* For an and the field holds the value and everything outside it is one; for an or and an xor everything outside is zero. */
	if (inst->rmw_op == IR_RMW_AND) {
		funct5 = RV_AMO_AND;
		complement = rv_new_register(isel, RV_CLASS_GPR);
		rv_emit_rri(isel, RV_XORI, complement, value, -1);
		rv_zero_extend_register(isel, narrow, complement, inst->type);
		rv_emit_rrr(isel, RV_SLL, shifted, narrow, shift);
		rv_emit_rri(isel, RV_XORI, shifted, shifted, -1);
	} else {
		funct5 = RV_AMO_OR;
		if (inst->rmw_op == IR_RMW_XOR)
			funct5 = RV_AMO_XOR;

		rv_zero_extend_register(isel, narrow, value, inst->type);
		rv_emit_rrr(isel, RV_SLL, shifted, narrow, shift);
	}

	/* The AMO returns the old word; the old field is cut out of it. */
	old_word = rv_new_register(isel, RV_CLASS_GPR);
	amo = rv_append(isel, RV_AMO, 4);
	amo->op[0] = rv_reg_operand(old_word);
	amo->op[1] = rv_reg_operand(word_address);
	amo->op[2] = rv_reg_operand(shifted);
	amo->op[3] = rv_imm_operand((int64_t)(ordering | (funct5 << RV_ATOMIC_FUNCT5_SHIFT)));
	rv_emit_rrr(isel, RV_SRL, result, old_word, shift);
	rv_canonicalize(isel, result, inst->type);
}

/*
 * Lowers the exchange of a byte or a halfword up to the point where the old field is known.
 *
 * The expected value is read from its object into a register, the three registers of the sub-word pseudo-instruction
 * are filled by copies (the new value too, even when it is zero), and the old field is cut out of the word the loop
 * read last.  Returns the old field in the canonical form and sets the expected value, which the caller compares it with.
 */
static cg_reg
rv_lower_subword_exchange(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	cg_reg address,
	const struct cg_operand *expected_memory,
	cg_reg *expected)
{
	struct cg_inst *pseudo;
	cg_reg desired;
	cg_reg shift;
	cg_reg old_word;
	cg_reg found;
	unsigned size;

	size = ir_type_size(inst->type);

	/* The expected value in the canonical form, the new value, and the shift of the field. */
	*expected = rv_new_register(isel, RV_CLASS_GPR);
	rv_emit2(isel, rv_load_opcode(size), rv_reg_operand(*expected), *expected_memory);
	desired = rv_value(isel, &inst->a[2], inst->type);
	shift = rv_field_shift(isel, address);

	/* The loop works on t0 to t2 and nothing else is in between. */
	rv_emit_rr(isel, RV_MV, RV_X5, *expected);
	rv_emit_rr(isel, RV_MV, RV_X6, address);
	rv_emit_rr(isel, RV_MV, RV_X7, desired);
	pseudo = rv_append(isel, RV_ATOMIC_SUBWORD, 3);
	pseudo->op[0] = cg_opd_reg(RV_X5, size);
	pseudo->op[1] = rv_reg_operand(RV_X6);
	pseudo->op[2] = rv_reg_operand(RV_X7);

	/* The old field is cut out of the word that was read. */
	old_word = rv_new_register(isel, RV_CLASS_GPR);
	rv_emit_rr(isel, RV_MV, old_word, RV_X5);
	found = rv_new_register(isel, RV_CLASS_GPR);
	rv_emit_rrr(isel, RV_SRL, found, old_word, shift);
	rv_canonicalize(isel, found, inst->type);

	/* Succeeded: the old field. */
	return found;
}

/*
 * Lowers an atomic read-modify-write of a word or a doubleword into one AMO instruction.
 *
 * A subtraction adds the negated value.  The result is the old value, which the
 * instruction sign-extends for a word.
 *
 * Values referenced: [RVISA] "A" Standard Extension (amoswap, amoadd, amoxor, amoand, amoor
 * with the aq and rl bits).
 */
static void
rv_lower_atomic_rmw(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_inst *amo;
	cg_reg address;
	cg_reg value;
	cg_reg negated;
	cg_reg result;
	unsigned funct5;
	unsigned bits;
	unsigned size;

	size = ir_type_size(inst->type);

	/* A byte or a halfword is changed inside the aligned word that holds it. */
	if (size < 4) {
		rv_lower_subword_rmw(isel, inst);
		return;
	}

	/* Picks the operation. */
	switch (inst->rmw_op) {
	case IR_RMW_XCHG:
		funct5 = RV_AMO_SWAP;
		break;

	case IR_RMW_AND:
		funct5 = RV_AMO_AND;
		break;

	case IR_RMW_OR:
		funct5 = RV_AMO_OR;
		break;

	case IR_RMW_XOR:
		funct5 = RV_AMO_XOR;
		break;

	default:
		funct5 = RV_AMO_ADD;
		break;
	}

	address = rv_value(isel, &inst->a[0], IR_I64);
	value = rv_value(isel, &inst->a[1], inst->type);

	/* A subtraction adds the negated value. */
	if (inst->rmw_op == IR_RMW_SUB) {
		negated = rv_new_register(isel, RV_CLASS_GPR);
		if (size == 4)
			rv_emit_rrr(isel, RV_SUBW, negated, RV_ZERO, value);
		else
			rv_emit_rrr(isel, RV_SUB, negated, RV_ZERO, value);

		value = negated;
	}

	/* The old value goes to the result register. */
	result = isel->vreg_map[inst->result];

	/* The width, the ordering and the operation are in the immediate. */
	bits = rv_atomic_ordering(inst->order) | (funct5 << RV_ATOMIC_FUNCT5_SHIFT);
	if (size == 8)
		bits |= RV_ATOMIC_WIDE;

	amo = rv_append(isel, RV_AMO, 4);
	amo->op[0] = rv_reg_operand(result);
	amo->op[1] = rv_reg_operand(address);
	amo->op[2] = rv_reg_operand(value);
	amo->op[3] = rv_imm_operand((int64_t)bits);
}

/*
 * Lowers a compare-and-exchange of a word or a doubleword.
 *
 * The expected value is loaded into t1 (x6) and the desired value copied into t2 (x7), so that
 * the pseudo-instruction has two vregs only (address and old value) and the allocator
 * keeps within its scratch registers.  The loop is the same for every order, which is
 * the strongest one: lr.aqrl and sc.rl.  The result is 1 when the old value is the
 * expected one; otherwise the old value is stored where the expected value was.
 *
 * Values referenced: [RVISA] "A" Standard Extension and the LR/SC mapping of the table
 * "Mappings from C/C++ primitives to RISC-V primitives" (seq_cst: lr.aqrl, sc.rl).
 */
static void
rv_lower_cmpxchg(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_inst *swap;
	struct cg_inst *branch;
	struct cg_operand memory;
	cg_reg address;
	cg_reg expected_address;
	cg_reg desired;
	cg_reg old;
	cg_reg comparand;
	cg_reg difference;
	cg_reg result;
	uint32_t store_block;
	uint32_t join_block;
	unsigned size;

	size = ir_type_size(inst->type);
	address = rv_value(isel, &inst->a[0], IR_I64);
	expected_address = rv_value(isel, &inst->a[1], IR_I64);
	memory = rv_memory(expected_address, 0, -1, size);

	/* A byte or a halfword is exchanged inside the aligned word that holds it. */
	if (size < 4) {
		old = rv_lower_subword_exchange(isel, inst, address, &memory, &comparand);
	} else {
		/* The desired value is made first: making it may call a function that overwrites t1 and t2. */
		desired = rv_value(isel, &inst->a[2], inst->type);

		/* The expected value is read into t1, and the desired value is moved to t2 unless it is zero. */
		comparand = RV_X6;
		rv_emit2(isel, rv_load_opcode(size), rv_reg_operand(comparand), memory);
		if (desired != RV_ZERO) {
			rv_emit_rr(isel, RV_MV, RV_X7, desired);
			desired = RV_X7;
		}

		/* The loop leaves the old value in a register of the width of the access. */
		old = rv_new_register(isel, RV_CLASS_GPR);
		swap = rv_append(isel, RV_CAS, 4);
		swap->op[0] = cg_opd_reg(old, size);
		swap->op[1] = rv_reg_operand(address);
		swap->op[2] = rv_reg_operand(comparand);
		swap->op[3] = rv_reg_operand(desired);
	}

	/* The exchange succeeded when the old value is the expected one. */
	difference = rv_new_register(isel, RV_CLASS_GPR);
	rv_emit_rrr(isel, RV_SUB, difference, old, comparand);
	result = isel->vreg_map[inst->result];
	rv_emit_rri(isel, RV_SLTIU, result, difference, 1);

	/* A failure writes the old value over the expected one, which a success leaves alone. */
	store_block = rv_new_block(isel);
	join_block = rv_new_block(isel);
	branch = rv_append(isel, RV_BCC, 4);
	branch->op[0] = rv_imm_operand(RV_CC_NE);
	branch->op[1] = rv_reg_operand(result);
	branch->op[2] = rv_reg_operand(RV_ZERO);
	branch->op[3] = cg_opd_block(join_block);
	rv_emit1(isel, RV_J, cg_opd_block(store_block));

	isel->current = store_block;
	rv_emit2(isel, rv_store_opcode(size), memory, rv_reg_operand(old));
	rv_emit1(isel, RV_J, cg_opd_block(join_block));

	/* The instructions that follow go to the joined block. */
	isel->current = join_block;
}

/*
 * Lowers a fence.
 *
 * A signal fence and a relaxed fence emit nothing.
 *
 * Values referenced: [RVISA] Table "Mappings from C/C++ primitives to RISC-V primitives"
 * (acquire: fence r,rw; release: fence rw,w; acq_rel: fence.tso; seq_cst: fence rw,rw);
 * consume is acquire.
 */
static void
rv_lower_fence(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	unsigned readwrite;

	readwrite = RV_FENCE_R | RV_FENCE_W;

	/* A signal fence orders nothing between processors. */
	if ((inst->flags & IR_FLAG_SIGNAL_FENCE) != 0)
		return;

	/* Each order has its own fence. */
	switch (inst->order) {
	case IR_ORDER_RELAXED:
		break;

	case IR_ORDER_CONSUME:
	case IR_ORDER_ACQUIRE:
		rv_emit_fence_sets(isel, RV_FENCE_R, readwrite, 0);
		break;

	case IR_ORDER_RELEASE:
		rv_emit_fence_sets(isel, readwrite, RV_FENCE_W, 0);
		break;

	case IR_ORDER_ACQ_REL:
		rv_emit_fence_sets(isel, readwrite, readwrite, RV_FENCE_FM_TSO);
		break;

	default:
		rv_emit_fence_sets(isel, readwrite, readwrite, 0);
		break;
	}
}

/* Returns the register a clobber names (the ABI name the IR keeps), or CG_REG_NONE. */
static cg_reg
rv_asm_clobber_register(
	const char *name)
{
	cg_reg reg;

	/* Compares the name with the ABI name of every register. */
	for (reg = RV_X0;
	     reg <= RV_F31;
	     reg++) {
		if (strcmp(name, rv_register_name(reg, 8)) == 0)
			return reg;
	}

	/* Succeeded: the name is no register. */
	return CG_REG_NONE;
}

/* Returns the first register of an allocation table that is not taken, or CG_REG_NONE. */
static cg_reg
rv_asm_first_free(
	const cg_reg *table,
	const unsigned char *taken)
{
	unsigned position;

	/* Walks the table in its preference order. */
	for (position = 0;
	     table[position] != CG_REG_NONE;
	     position++) {
		if (taken[table[position]] == 0)
			return table[position];
	}

	/* Succeeded: every register of the table is taken. */
	return CG_REG_NONE;
}

/* Tells whether a CG_REG_NONE-terminated list holds a register. */
static int
rv_asm_list_has(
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
rv_asm_add(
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

/*
 * Chooses the physical register of every operand of an inline assembly
 * statement that needs one: the outputs take the first allocatable register
 * that no clobber and no earlier output uses, the matching inputs take the
 * register of their output, and the other inputs and the addresses of the
 * memory operands take one that no output, no clobber and no earlier choice
 * uses.  No input shares a register with an output it is not tied to.
 * Returns 0, or -1 after a diagnostic when no register is left.
 */
static int
rv_asm_choose_registers(
	struct rv_isel *isel,
	const struct ir_inst *inst,
	cg_reg *place)
{
	const struct ir_asm *description;
	const struct ir_asm_operand *operand;
	const cg_reg *table;
	unsigned char taken[RV_REG_LIMIT];
	cg_reg reg;
	unsigned number;

	description = inst->inline_asm;
	memset(taken, 0, sizeof(taken));

	/* The registers the statement destroys. */
	for (number = 0;
	     number < description->clobber_count;
	     number++) {
		reg = rv_asm_clobber_register(description->clobbers[number]);
		if (reg == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "asm clobber that names no register");

		taken[reg] = 1;
	}

	/* The outputs that are in a register take one that nothing else is using. */
	for (number = 0;
	     number < description->operand_count;
	     number++)
		place[number] = CG_REG_NONE;

	/* The operands that are register variables are in the registers their variables name. */
	for (number = 0;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->reg == NULL)
			continue;

		reg = rv_asm_clobber_register(operand->reg);
		if (reg == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "asm operand in a register that names no register");

		/* The spill reloads of the other inputs would overwrite it. */
		if (rv_asm_list_has(rv_gpr_scratch, reg) || rv_asm_list_has(rv_fpr_scratch, reg)) {
			zc_error(isel->diag, &inst->loc, "%s: register variable in %s, which this compiler keeps for spill code, is not supported", isel->out->name, operand->reg);
			return -1;
		}

		place[number] = reg;
		taken[reg] = 1;
	}

	for (number = 0;
	     number < description->output_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->letter != 'r' && operand->letter != 'f')
			continue;

		if (place[number] != CG_REG_NONE)
			continue;

		table = rv_gpr_allocatable;
		if (operand->letter == 'f')
			table = rv_fpr_allocatable;

		reg = rv_asm_first_free(table, taken);
		if (reg == CG_REG_NONE) {
			zc_error(isel->diag, &inst->loc, "%s: no register is left for asm operand %u", isel->out->name, number);
			return -1;
		}

		place[number] = reg;
		taken[reg] = 1;
	}

	/* An input that matches an output is in the register of that output. */
	for (number = description->output_count;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->letter < '0' || operand->letter > '9')
			continue;

		place[number] = place[operand->letter - '0'];
	}

	/* The other inputs and the memory operands take a register that no output, no clobber and no earlier choice uses. */
	for (number = 0;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		if (place[number] != CG_REG_NONE)
			continue;

		if (operand->letter != 'r' && operand->letter != 'f' && operand->letter != 'm')
			continue;

		table = rv_gpr_allocatable;
		if (operand->letter == 'f')
			table = rv_fpr_allocatable;

		reg = rv_asm_first_free(table, taken);
		if (reg == CG_REG_NONE) {
			zc_error(isel->diag, &inst->loc, "%s: no register is left for asm operand %u", isel->out->name, number);
			return -1;
		}

		place[number] = reg;
		taken[reg] = 1;
	}

	/* Succeeded: every operand that needs a register has one. */
	return 0;
}

/*
 * Lowers an inline assembly statement: the inputs are put into their
 * registers, one RV_ASM instruction stands for the text, and the outputs are
 * stored from their registers.  Like a call, the values are all evaluated
 * before any fixed register is written.
 */
static void
rv_lower_asm(
	struct rv_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_asm *description;
	const struct ir_asm_operand *operand;
	struct cg_asm *result;
	struct cg_asm_operand *placed;
	struct cg_inst *machine;
	cg_reg values[IR_ASM_MAX_OPERANDS];
	cg_reg place[IR_ASM_MAX_OPERANDS];
	cg_reg base;
	cg_reg reg;
	int64_t disp;
	int32_t slot;
	unsigned size;
	unsigned number;
	unsigned reg_class;
	int status;

	description = inst->inline_asm;

	/* Decides every register first, so that nothing is written when none is left. */
	status = rv_asm_choose_registers(isel, inst, place);
	if (status != 0)
		return;

	/* Evaluates every input, and the address of every memory output, before a fixed register is written. */
	for (number = 0;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		values[number] = CG_REG_NONE;

		if (operand->letter == 'i' || operand->letter == 'n')
			continue;

		if (operand->letter == 'm') {
			values[number] = rv_value(isel, &operand->value, IR_I64);
			continue;
		}

		if (number < description->output_count)
			continue;

		if (operand->value.kind == IR_OPD_IMM)
			continue;

		values[number] = rv_value(isel, &operand->value, operand->type);
	}

	/* Puts the inputs in their registers, then the addresses of the memory outputs. */
	for (number = description->output_count;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->letter == 'i' || operand->letter == 'n')
			continue;

		if (operand->letter == 'm') {
			rv_emit_rr(isel, RV_MV, place[number], values[number]);
			continue;
		}

		size = ir_type_size(operand->type);
		if (operand->value.kind == IR_OPD_IMM)
			rv_move_constant(isel, place[number], rv_sign_extend(operand->value.u.imm, size));
		else if (operand->type == IR_F32)
			rv_emit_rr(isel, RV_FMV_S, place[number], values[number]);
		else if (operand->type == IR_F64)
			rv_emit_rr(isel, RV_FMV_D, place[number], values[number]);
		else
			rv_emit_rr(isel, RV_MV, place[number], values[number]);
	}

	for (number = 0;
	     number < description->output_count;
	     number++) {
		if (description->operands[number].letter == 'm')
			rv_emit_rr(isel, RV_MV, place[number], values[number]);
	}

	/* Describes the statement for allocation and emission. */
	result = zc_arena_alloc(isel->arena, sizeof(*result), 8);
	memset(result, 0, sizeof(*result));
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
		memset(&placed[number], 0, sizeof(placed[number]));
		if (operand->letter == 'm') {
			placed[number].kind = CG_ASM_MEM;
			placed[number].reg = place[number];
			placed[number].size = 8;
		} else if (operand->letter == 'i' || operand->letter == 'n') {
			placed[number].kind = CG_ASM_IMM;
			placed[number].imm = rv_sign_extend(operand->value.u.imm, size);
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
			rv_asm_add(result->uses, placed[number].reg);
		else if (placed[number].kind == CG_ASM_REG && number >= description->output_count)
			rv_asm_add(result->uses, placed[number].reg);
	}

	/* What it writes: the registers of the outputs. */
	for (number = 0;
	     number < description->output_count;
	     number++) {
		if (placed[number].kind == CG_ASM_REG)
			rv_asm_add(result->defs, placed[number].reg);
	}

	/* What it destroys, by register number. */
	for (reg = RV_X0;
	     reg <= RV_F31;
	     reg++) {
		for (number = 0;
		     number < description->clobber_count;
		     number++) {
			if (strcmp(description->clobbers[number], rv_register_name(reg, 8)) == 0) {
				rv_asm_add(result->clobbers, reg);
				break;
			}
		}
	}

	machine = rv_append(isel, RV_ASM, 0);
	machine->inline_asm = result;

	/* The outputs are stored from their registers. */
	for (number = 0;
	     number < description->output_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->letter == 'm')
			continue;

		size = ir_type_size(operand->type);
		rv_address(isel, &operand->value, 0, &base, &disp, &slot);
		if (operand->type == IR_F32)
			rv_emit2(isel, RV_FSW, rv_memory(base, disp, slot, size), rv_reg_operand(place[number]));
		else if (operand->type == IR_F64)
			rv_emit2(isel, RV_FSD, rv_memory(base, disp, slot, size), rv_reg_operand(place[number]));
		else
			rv_emit2(isel, rv_store_opcode(size), rv_memory(base, disp, slot, size), rv_reg_operand(place[number]));
	}

	/* Allocation does not count a fixed register as used, so the callee-saved registers the statement writes or destroys are recorded here for the prologue. */
	for (reg = RV_X0;
	     reg <= RV_F31;
	     reg++) {
		if (reg >= 64)
			break;

		reg_class = RV_CLASS_GPR;
		if (reg >= RV_F0)
			reg_class = RV_CLASS_FPR;

		if (((rv_classes[reg_class].callee_saved >> reg) & 1U) == 0)
			continue;

		if (!rv_asm_list_has(result->uses, reg) && !rv_asm_list_has(result->defs, reg) && !rv_asm_list_has(result->clobbers, reg))
			continue;

		isel->out->used_callee_saved |= (uint64_t)1 << reg;
	}
}
