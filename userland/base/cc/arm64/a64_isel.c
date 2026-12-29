/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for arm64: IR into MIR over virtual registers, with
 * the values the calling convention fixes copied into their registers
 * around each instruction, narrow integers extended before the operations
 * that read their upper bits, and position-independent addresses (adrp and
 * add for local definitions, a GOT load otherwise).
 *
 * Every integer value of a narrow type (I8, I16, I32) lives in the low half
 * of a general register whose upper bits are not defined; an operation that
 * reads those bits (a comparison, a division, a right shift, a conversion)
 * extends the value first.  Register operands are 4 bytes (a w register) or
 * 8 bytes (an x register); a memory operand carries the size of the access.
 * A stack slot that stands for the first stacked argument of the function
 * has size 0 and is placed by the frame layout.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "arm64/a64.h"

/* Functions larger than this many bytes of inline copy go to the library. */
#define A64_INLINE_BLOCK_LIMIT	128U

/* A switch needs at least this many cases to become a jump table. */
#define A64_JUMP_TABLE_MINIMUM	4U

/* The most entries a jump table may have. */
#define A64_JUMP_TABLE_LIMIT	65536U

/* The size of the va_list object and the offsets of its fields. */
#define A64_VA_STACK	0
#define A64_VA_GR_TOP	8
#define A64_VA_VR_TOP	16
#define A64_VA_GR_OFFS	24
#define A64_VA_VR_OFFS	28
#define A64_VA_LIST_SIZE	32

/* Every byte set to one: multiplying a byte by it repeats the byte through a 64-bit word. */
#define A64_BYTE_REPEAT	(((uint64_t)0x01010101UL << 32) | (uint64_t)0x01010101UL)

/* The sizes of the variadic register save areas: 8 x registers and 8 q registers. */
#define A64_GR_SAVE_SIZE	64
#define A64_VR_SAVE_SIZE	128

/*
 * The general registers of the arguments: x0 to x7.
 *
 * Values referenced: [AAPCS64] 2026Q3, "General-purpose Registers" and "SIMD and Floating-Point
 * Registers" (the argument registers r0-r7 and v0-v7).
 */
static const cg_reg a64_gpr_argument_registers[8] = {
	A64_X0, A64_X1, A64_X2, A64_X3, A64_X4, A64_X5, A64_X6, A64_X7
};

/* The V registers of the floating arguments (see a64_gpr_argument_registers). */
static const cg_reg a64_fpr_argument_registers[8] = {
	A64_V0, A64_V1, A64_V2, A64_V3, A64_V4, A64_V5, A64_V6, A64_V7
};

/*
 * The registers every call destroys (caller-saved, x16, x17 and v16 to v31
 * included), CG_REG_NONE-terminated.  x18 is the platform register and is
 * never used; v8 to v15 keep their low 64 bits, so they are callee-saved.
 *
 * Values referenced: [AAPCS64] 2026Q3, "General-purpose Registers" (r0-r15 are caller-saved, r16 and
 * r17 are the intra-procedure-call scratch registers) and "SIMD and Floating-Point Registers"
 * (v8-v15 are callee-saved in their low 64 bits).
 */
static const cg_reg a64_call_clobbers[] = {
	A64_X0, A64_X1, A64_X2, A64_X3, A64_X4, A64_X5, A64_X6, A64_X7,
	A64_X8, A64_X9, A64_X10, A64_X11, A64_X12, A64_X13, A64_X14, A64_X15,
	A64_X16, A64_X17,
	A64_V0, A64_V1, A64_V2, A64_V3, A64_V4, A64_V5, A64_V6, A64_V7,
	A64_V16, A64_V17, A64_V18, A64_V19, A64_V20, A64_V21, A64_V22, A64_V23,
	A64_V24, A64_V25, A64_V26, A64_V27, A64_V28, A64_V29, A64_V30, A64_V31,
	CG_REG_NONE
};

/* The registers a call may write as results: x0, x1, v0 to v3. */
static const cg_reg a64_call_results[] = {
	A64_X0, A64_X1, A64_V0, A64_V1, A64_V2, A64_V3, CG_REG_NONE
};

/*
 * The fixed registers of the atomic loop pseudo-instructions: x9 is the address, x10 the operand or the expected
 * value, x11 the new value of a compare-and-exchange, x12 the old value read, x13 the new value of a
 * read-modify-write and x15 the status of the store-exclusive.
 *
 * Values referenced: [ARMARM] B2.9 "Synchronization and semaphores" (the store-exclusive writes a 32-bit status
 * register that is 0 when the store succeeded).
 */
static const cg_reg a64_rmw_uses[] = { A64_X9, A64_X10, CG_REG_NONE };
static const cg_reg a64_cmpxchg_uses[] = { A64_X9, A64_X10, A64_X11, CG_REG_NONE };
static const cg_reg a64_loop_results[] = { A64_X12, CG_REG_NONE };
static const cg_reg a64_rmw_clobbers[] = { A64_X13, A64_X15, CG_REG_NONE };
static const cg_reg a64_cmpxchg_clobbers[] = { A64_X15, CG_REG_NONE };

/*
 * The implicit uses of the call being described, built from the register
 * masks in the BL's operand (terminated).  Rewritten each time the target
 * is asked about a call, so a caller keeps the answer only until its next
 * question.
 */
static cg_reg a64_call_uses_buffer[19];

/*
 * The implicit uses of a return, by the number of x registers (0..2) and the
 * number of V registers (0..4) it returns in: x0.. then v0.., terminated.
 * Filled once by a64_init_call_tables; empty lists until then.
 */
static cg_reg a64_return_uses[3][5][7];

/*
 * Whether a64_init_call_tables has filled the return table: 0 until the
 * first lowering or the first question about an instruction, which fill it
 * for the rest of the run.  The table depends on nothing else, so whoever
 * fills it first gets the same result.
 */
static int a64_tables_ready;

/*
 * The general registers allocation may use, in preference order: the
 * caller-saved ones first so that a leaf function saves nothing.  x15 is
 * kept for frame addresses, x16 and x17 are the spill scratch registers,
 * x18 is the platform register, x29 is the frame pointer and x30 the link
 * register.
 */
static const cg_reg a64_gpr_allocatable[] = {
	A64_X9, A64_X10, A64_X11, A64_X12, A64_X13, A64_X14,
	A64_X0, A64_X1, A64_X2, A64_X3, A64_X4, A64_X5, A64_X6, A64_X7, A64_X8,
	A64_X19, A64_X20, A64_X21, A64_X22, A64_X23, A64_X24, A64_X25, A64_X26, A64_X27, A64_X28,
	CG_REG_NONE
};

/* The two general registers reserved for spill reloads. */
static const cg_reg a64_gpr_scratch[] = {
	A64_X16, A64_X17, CG_REG_NONE
};

/* The V registers allocation may use, in preference order: caller-saved first. */
static const cg_reg a64_fpr_allocatable[] = {
	A64_V16, A64_V17, A64_V18, A64_V19, A64_V20, A64_V21, A64_V22, A64_V23,
	A64_V24, A64_V25, A64_V26, A64_V27, A64_V28, A64_V29,
	A64_V0, A64_V1, A64_V2, A64_V3, A64_V4, A64_V5, A64_V6, A64_V7,
	A64_V8, A64_V9, A64_V10, A64_V11, A64_V12, A64_V13, A64_V14, A64_V15,
	CG_REG_NONE
};

/* The two V registers reserved for spill reloads. */
static const cg_reg a64_fpr_scratch[] = {
	A64_V30, A64_V31, CG_REG_NONE
};

/*
 * The register classes: general registers and V registers.  Only x19 to x28
 * and the low halves of v8 to v15 survive a call; a spilled V value is one
 * float or double, so it takes 8 bytes (long double values never live in a
 * register).
 *
 * Values referenced: [AAPCS64] 2026Q3, "General-purpose Registers" (r19-r28 are callee-saved) and
 * "SIMD and Floating-Point Registers" (v8-v15 are callee-saved).
 */
static const struct cg_reg_class a64_classes[2] = {
	{ "gpr", 8, a64_gpr_allocatable, a64_gpr_scratch,
	  ((uint64_t)1 << A64_X19) | ((uint64_t)1 << A64_X20) | ((uint64_t)1 << A64_X21) |
	  ((uint64_t)1 << A64_X22) | ((uint64_t)1 << A64_X23) | ((uint64_t)1 << A64_X24) |
	  ((uint64_t)1 << A64_X25) | ((uint64_t)1 << A64_X26) | ((uint64_t)1 << A64_X27) |
	  ((uint64_t)1 << A64_X28) },
	{ "fpr", 8, a64_fpr_allocatable, a64_fpr_scratch,
	  ((uint64_t)1 << A64_V8) | ((uint64_t)1 << A64_V9) | ((uint64_t)1 << A64_V10) |
	  ((uint64_t)1 << A64_V11) | ((uint64_t)1 << A64_V12) | ((uint64_t)1 << A64_V13) |
	  ((uint64_t)1 << A64_V14) | ((uint64_t)1 << A64_V15) }
};

/*
 * IR integer comparison condition (enum ir_cond from IR_EQ) -> arm64 condition code.
 *
 * Values referenced: [ARMARM] C1.2.4 "Condition code" (EQ, NE, GE, LT, GT, LE for signed order;
 * HS, LO, HI, LS for unsigned order).
 */
static const unsigned char a64_icmp_condition[10] = {
	A64_CC_EQ, A64_CC_NE, A64_CC_LT, A64_CC_LE, A64_CC_GT, A64_CC_GE,
	A64_CC_LO, A64_CC_LS, A64_CC_HI, A64_CC_HS
};

/*
 * The code generator of arm64.
 */
const struct cg_target_ops a64_cg_target_ops = {
	&zc_target_arm64,
	2,
	a64_classes,
	a64_lower_function,
	a64_operand_info,
	a64_successors,
	a64_spill_code,
	a64_finish_frame,
	a64_emit_body,
	a64_register_name,
	NULL,
	a64_address_code
};

static void a64_init_call_tables(void);
static void a64_count_uses(struct a64_isel *isel);
static void a64_map_registers(struct a64_isel *isel);
static void a64_lower_entry(struct a64_isel *isel);
static void a64_lower_block(struct a64_isel *isel, const struct ir_block *block);
static void a64_lower_inst(struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static void a64_lower_global_address(struct a64_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
static int a64_symbol_is_local(const struct ir_module *module, uint32_t symbol);
static void a64_lower_binary(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_division(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_shift(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_icmp(struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
static int a64_lower_test_branch_icmp(struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
static int a64_test_branch_and_fused(const struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next, const struct ir_inst *third, const struct ir_operand **val_op_out, unsigned *bit_out, uint32_t *opcode_out);
static void a64_lower_test_branch_and(struct a64_isel *isel, const struct ir_operand *val_op, enum ir_type type, unsigned bit, uint32_t opcode, const struct ir_inst *branch);
static void a64_extend_for_compare(struct a64_isel *isel, cg_reg *left, cg_reg *right, enum ir_type type, int is_signed);
static void a64_lower_int_conversion(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_load(struct a64_isel *isel, const struct ir_inst *inst);
static int a64_load_extend_fused(const struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static void a64_lower_load_extend(struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static void a64_lower_store(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_memcpy(struct a64_isel *isel, const struct ir_operand *dst, const struct ir_operand *src, uint64_t size, unsigned align);
static void a64_lower_memset(struct a64_isel *isel, const struct ir_operand *dst, const struct ir_operand *byte, uint64_t size, unsigned align);
static void a64_lower_alloca(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_call(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_return(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_branch(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_switch(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_vastart(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_vaarg(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_load_pieces(struct a64_isel *isel, cg_reg dst, const struct cg_operand *address, unsigned size);
static void a64_store_pieces(struct a64_isel *isel, const struct cg_operand *address, cg_reg src, unsigned size);
static void a64_lower_stacksave(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_stackrestore(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_tls_address(struct a64_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
static void a64_lower_atomic_load(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_atomic_store(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_atomic_rmw(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_cmpxchg(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_fence(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_asm(struct a64_isel *isel, const struct ir_inst *inst);

/* The helpers of this file that the design does not name. */
static void a64_note_use(unsigned *use_count, const struct ir_operand *operand);
static struct cg_inst *a64_append(struct a64_isel *isel, uint32_t opcode, unsigned operand_count);
static uint32_t a64_new_block(struct a64_isel *isel);
static int64_t a64_sign_extend(uint64_t value, unsigned bytes);
static int a64_displacement_fits(int64_t disp, unsigned size);
static struct cg_operand a64_memory_base(struct a64_isel *isel, cg_reg base, int64_t disp, unsigned size);
static cg_reg a64_memory_address(struct a64_isel *isel, const struct cg_operand *memory);
static void a64_add_constant(struct a64_isel *isel, cg_reg dst, cg_reg src, int64_t value);
static void a64_fill_memory(struct a64_isel *isel, const struct cg_operand *dst, cg_reg pattern, uint64_t size);
static void a64_call_runtime(struct a64_isel *isel, const char *name, const struct cg_operand *arguments, unsigned count);
static int64_t a64_pack_call(unsigned gpr_mask, unsigned fpr_mask, unsigned uses_x8, uint64_t stack_bytes);
static int32_t a64_entry_args_slot(struct a64_isel *isel);
static int a64_foldable_slot_address(const struct ir_inst *inst);
static int a64_address_allows(enum ir_type access_type, unsigned scale, unsigned extend, int64_t disp, void *ctx);
static int a64_alu_has_redef(const struct ir_block *block, uint32_t start_pos, uint32_t end_pos, ir_vreg vreg);
static int a64_match_alu_mod(const struct a64_isel *isel, const unsigned *definition_count, const struct ir_inst *const *definition, const uint32_t *definition_block, const uint32_t *definition_pos, uint32_t block_number, uint32_t use_pos, const struct ir_inst *use_inst, ir_vreg cand_rhs, unsigned *mod_kind_out, unsigned *mod_shift_out, ir_vreg *rhs_vreg_out, uint32_t *src_id_out);
static void a64_find_folded_alu(struct a64_isel *isel, const unsigned *definition_count, const struct ir_inst *const *definition, const uint32_t *definition_block, const uint32_t *definition_pos);
static void a64_lower_copy(struct a64_isel *isel, const struct ir_inst *inst);
static int a64_lower_mul_const(struct a64_isel *isel, cg_reg result, cg_reg left, enum ir_type type, unsigned size, uint64_t imm);
static void a64_lower_constant(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_lower_unary(struct a64_isel *isel, const struct ir_inst *inst);
static void a64_emit_compare_constant(struct a64_isel *isel, cg_reg reg, int64_t value, unsigned size);
static cg_reg a64_extended(struct a64_isel *isel, const struct ir_operand *operand, enum ir_type type, int is_signed);
static void a64_load_part(struct a64_isel *isel, cg_reg dst, const struct a64_part *part, const struct cg_operand *object);
static void a64_store_part(struct a64_isel *isel, const struct cg_operand *object, const struct a64_part *part, cg_reg src);
static void a64_store_stack_argument(struct a64_isel *isel, const struct ir_call_arg *argument, const struct a64_arg_loc *loc, cg_reg pointer);
static void a64_place_register_argument(struct a64_isel *isel, const struct ir_call_arg *argument, const struct a64_arg_loc *loc, cg_reg pointer, unsigned *gpr_mask, unsigned *fpr_mask);
static void a64_take_call_result(struct a64_isel *isel, const struct ir_inst *inst, const struct a64_arg_loc *ret);
static void a64_lower_switch_table(struct a64_isel *isel, const struct ir_inst *inst, cg_reg value);
static void a64_lower_switch_chain(struct a64_isel *isel, const struct ir_inst *inst, cg_reg value);
static void a64_va_take_value(struct a64_isel *isel, const struct ir_inst *inst, const struct a64_classification *cls, const struct cg_operand *source, const struct cg_operand *dest);
static void a64_fill_call_uses(uint64_t packed);

/*
 * Lowers one IR function into MIR with virtual registers: the calling convention, then each instruction: 0, or -1 after a diagnostic.
 */
int
a64_lower_function(
	struct cg_func *out,
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
{
	struct a64_isel isel;
	struct cg_width_rules width_rules;
	unsigned long errors_before;
	uint32_t block_count;
	uint32_t block_number;

	/* Fills the implicit-use table that the description of a return reads. */
	a64_init_call_tables();

	/* Starts the state of this function with the output, the module and no maps yet. */
	memset(&isel, 0, sizeof(isel));
	isel.out = out;
	isel.module = module;
	isel.func = func;
	isel.diag = diag;
	isel.arena = out->arena;
	isel.indirect_result = CG_REG_NONE;
	isel.gr_save_slot = -1;
	isel.vr_save_slot = -1;
	isel.entry_args_slot = -1;
	errors_before = diag->error_count;

	/* Counts the uses of each register, then gives every register and slot its machine form. */
	a64_count_uses(&isel);
	a64_map_registers(&isel);

	/* Computes bit widths when drop-extend is active. */
	if ((func->passes & IR_PASS_DROP_EXTEND) != 0) {
		width_rules.load_bits_8 = 8;
		width_rules.load_bits_16 = 16;
		width_rules.load_bits_32 = 32;
		width_rules.narrow_bits = 32;
		width_rules.subword_bits = 32;
		isel.vreg_widths = cg_width_compute(func, &width_rules);
	}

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
	a64_lower_entry(&isel);

	/* Lowers each IR block into its machine block. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		a64_lower_block(&isel, ir_block_at(func, block_number));

	free(isel.vreg_widths);
	isel.vreg_widths = NULL;

	/* Reports a function that had a form this lowering cannot do. */
	if (diag->error_count != errors_before)
		return -1;

	/* Succeeded: the function is in machine form with virtual registers. */
	return 0;
}

/*
 * Builds the list of registers a call reads from the register masks packed into its operand.
 */
static void
a64_fill_call_uses(
	uint64_t packed)
{
	unsigned count;
	unsigned number;

	count = 0;

	/* The x argument registers named in the low byte. */
	for (number = 0;
	     number < 8;
	     number++) {
		if ((packed & ((uint64_t)1 << number)) != 0) {
			a64_call_uses_buffer[count] = a64_gpr_argument_registers[number];
			count++;
		}
	}

	/* The V argument registers named in the second byte. */
	for (number = 0;
	     number < 8;
	     number++) {
		if ((packed & ((uint64_t)1 << (8 + number))) != 0) {
			a64_call_uses_buffer[count] = a64_fpr_argument_registers[number];
			count++;
		}
	}

	/* The address of a result in memory goes in x8. */
	if ((packed & ((uint64_t)1 << 16)) != 0) {
		a64_call_uses_buffer[count] = A64_X8;
		count++;
	}

	/* Ends the list. */
	a64_call_uses_buffer[count] = CG_REG_NONE;
}

/*
 * Reports the uses, definitions, fixed registers, clobbers and terminator, call and copy flags of one MIR instruction.
 */
void
a64_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	unsigned position;
	uint64_t packed;
	unsigned x_count;
	unsigned v_count;

	/* Fills the implicit-use table first, so that a return described before any lowering is complete. */
	a64_init_call_tables();

	/* Starts from an instruction that reads nothing, writes nothing and fixes nothing. */
	memset(info, 0, sizeof(*info));
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++)
		info->tied[position] = -1;

	/* Describes the instruction by its opcode. */
	switch (inst->opcode) {
	case A64_MOV:
	case A64_FMOV:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;

		/* Only a full-width move of one register to another may be dropped when both share a register: a w move clears the upper half. */
		if (inst->op[0].kind == CG_OPD_REG &&
		    inst->op[1].kind == CG_OPD_REG &&
		    inst->op[0].size == inst->op[1].size &&
		    (inst->opcode == A64_FMOV || inst->op[0].size == 8))
			info->is_copy = 1;
		break;

	case A64_MOVZ:
	case A64_MOVN:
	case A64_ORR_IMM_ZR:
	case A64_ADRP:
	case A64_CSET:
	case A64_ALLOCA_ADDR:
	case A64_MOV_FROM_SP:
	case A64_FMOV_ZERO:
	case A64_MRS_TP:
	case A64_TLS_IE:
		info->flags[0] = CG_DEF;
		break;

	case A64_MOVK:
		/* Replaces one 16-bit field and keeps the rest, so the register is both read and written. */
		info->flags[0] = CG_USE | CG_DEF;
		break;

	case A64_ADD:
	case A64_SUB:
	case A64_AND:
	case A64_ORR:
	case A64_EOR:
	case A64_MUL:
	case A64_UMULH:
	case A64_SMULH:
	case A64_SDIV:
	case A64_UDIV:
	case A64_LSL:
	case A64_LSR:
	case A64_ASR:
	case A64_ROR:
	case A64_ADD_LO12:
	case A64_LDR_GOT:
	case A64_FADD:
	case A64_FSUB:
	case A64_FMUL:
	case A64_FDIV:
	case A64_TLS_LE:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		info->flags[2] = CG_USE;
		break;

	case A64_MVN:
	case A64_NEG:
	case A64_SXTB:
	case A64_SXTH:
	case A64_SXTW:
	case A64_UXTB:
	case A64_UXTH:
	case A64_UXTW:
	case A64_REV16:
	case A64_REV:
	case A64_FMOV_TO_GPR:
	case A64_FMOV_FROM_GPR:
	case A64_FNEG:
	case A64_SCVTF:
	case A64_UCVTF:
	case A64_FCVTZS:
	case A64_FCVTZU:
	case A64_FCVT:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		break;

	case A64_CMP:
	case A64_FCMP:
		info->flags[0] = CG_USE;
		info->flags[1] = CG_USE;
		break;

	case A64_LDR:
	case A64_LDR_FP:
	case A64_LDAR:
		info->flags[0] = CG_DEF;
		break;

	case A64_STR:
	case A64_STR_FP:
	case A64_STLR:
	case A64_SUB_SP:
	case A64_MOV_TO_SP:
	case A64_CBZ:
	case A64_CBNZ:
	case A64_TBZ:
	case A64_TBNZ:
	case A64_JMP_TABLE:
		info->flags[0] = CG_USE;
		break;

	case A64_LDP:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_DEF;
		break;

	case A64_STP:
		info->flags[0] = CG_USE;
		info->flags[1] = CG_USE;
		break;

	case A64_B:
	case A64_BCOND:
	case A64_JT_TARGET:
	case A64_DMB:
	case A64_TRAP:
		break;

	case A64_BL:
		/* The callee, when it is in a register, is read. */
		info->flags[0] = CG_USE;
		info->is_call = 1;
		info->clobbers = a64_call_clobbers;
		info->implicit_defs = a64_call_results;

		/* The registers the arguments were placed in are read by the call. */
		packed = (uint64_t)inst->op[1].u.imm;
		a64_fill_call_uses(packed);
		info->implicit_uses = a64_call_uses_buffer;
		break;

	case A64_RET:
		/* The registers the result was placed in are read by the return. */
		packed = (uint64_t)inst->op[0].u.imm;
		x_count = (unsigned)(packed & 15U);
		v_count = (unsigned)((packed >> 4) & 15U);
		if (x_count > 2 || v_count > 4)
			zc_internal_error(__FILE__, __LINE__, "return of more registers than a result has");

		info->implicit_uses = a64_return_uses[x_count][v_count];
		break;

	case A64_ATOMIC_RMW_LOOP:
		/* The loop reads the address in x9 and the operand in x10, leaves the old value in x12 and destroys x13 and x15. */
		info->implicit_uses = a64_rmw_uses;
		info->implicit_defs = a64_loop_results;
		info->clobbers = a64_rmw_clobbers;
		break;

	case A64_CMPXCHG_LOOP:
		/* The loop reads the address in x9, the expected value in x10 and the new one in x11, leaves the old value in x12 and destroys x15. */
		info->implicit_uses = a64_cmpxchg_uses;
		info->implicit_defs = a64_loop_results;
		info->clobbers = a64_cmpxchg_clobbers;
		break;

	case A64_TLS_GD:
		/* The thread-local call works in fixed registers; its text is fixed by the pseudo-instruction. */
		info->is_call = 1;
		info->clobbers = a64_call_clobbers;
		info->implicit_defs = a64_call_results;
		break;

	case A64_ASM:
		/* An inline assembly statement reads, writes and destroys the registers its description lists, as a call does. */
		if (inst->inline_asm == NULL)
			zc_internal_error(__FILE__, __LINE__, "asm instruction without its description");

		info->implicit_uses = inst->inline_asm->uses;
		info->implicit_defs = inst->inline_asm->defs;
		info->clobbers = inst->inline_asm->clobbers;
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand information of an unknown opcode");
		break;
	}

	/* A register flag only means something on a register operand; an immediate, a memory operand or a symbol has none. */
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++) {
		if (inst->op[position].kind != CG_OPD_REG)
			info->flags[position] = 0;
	}

	/* The instructions that end a block. */
	switch (inst->opcode) {
	case A64_B:
	case A64_BCOND:
	case A64_CBZ:
	case A64_CBNZ:
	case A64_TBZ:
	case A64_TBNZ:
	case A64_RET:
	case A64_JMP_TABLE:
	case A64_JT_TARGET:
		info->is_terminator = 1;
		break;

	default:
		break;
	}
}

/*
 * Appends the blocks one terminator can reach.
 */
void
a64_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	uint32_t *target;
	unsigned position;

	/* A branch names its block in the first operand, a conditional one in the second. */
	switch (terminator->opcode) {
	case A64_B:
	case A64_JT_TARGET:
		position = 0;
		break;

	case A64_BCOND:
	case A64_CBZ:
	case A64_CBNZ:
		position = 1;
		break;

	case A64_TBZ:
	case A64_TBNZ:
		position = 2;
		break;

	case A64_JMP_TABLE:
	case A64_RET:
		/* The table's own entries follow it as JT_TARGET instructions, and a return goes nowhere. */
		return;

	default:
		zc_internal_error(__FILE__, __LINE__, "successors of an instruction that is not a terminator");
		return;
	}

	/* Adds the block that the branch can go to. */
	target = zc_vec_push(succs);
	*target = terminator->op[position].u.block;
}

/*
 * Fills the table of implicit uses of a return once.
 */
static void
a64_init_call_tables(void)
{
	unsigned x_count;
	unsigned v_count;
	unsigned number;
	unsigned count;

	/* Does nothing the second time. */
	if (a64_tables_ready)
		return;

	/* One list for each number of x and V result registers: x0.. first, then v0.., terminated. */
	for (x_count = 0;
	     x_count < 3;
	     x_count++) {
		for (v_count = 0;
		     v_count < 5;
		     v_count++) {
			count = 0;
			for (number = 0;
			     number < x_count;
			     number++) {
				a64_return_uses[x_count][v_count][count] = a64_gpr_argument_registers[number];
				count++;
			}

			for (number = 0;
			     number < v_count;
			     number++) {
				a64_return_uses[x_count][v_count][count] = a64_fpr_argument_registers[number];
				count++;
			}

			a64_return_uses[x_count][v_count][count] = CG_REG_NONE;
		}
	}

	/* Marks the table complete. */
	a64_tables_ready = 1;
}

/* Adds one operand's register to the use counts. */
static void
a64_note_use(
	unsigned *use_count,
	const struct ir_operand *operand)
{
	/* Only a register operand is a use of a register. */
	if (operand->kind == IR_OPD_VREG)
		use_count[operand->u.vreg]++;
}

/* Tells whether a definition is the address of a frame slot, which can be folded into one load or store. */
static int
a64_foldable_slot_address(
	const struct ir_inst *inst)
{
	/* The address of a slot is a constant offset from the frame. */
	if (inst->op == IR_SLOTADDR)
		return 1;

	/* Anything else is a value in a register. */
	return 0;
}

/* Counts the uses of every IR register of the function and finds the slot addresses that fold into a load or store. */
static void
a64_count_uses(
	struct a64_isel *isel)
{
	const struct ir_param *param;
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *inst;
	unsigned *definition_count;
	const struct ir_inst **definition;
	uint32_t *definition_block;
	uint32_t *definition_pos;
	size_t register_total;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	uint32_t total_insts;
	unsigned number;
	unsigned operand_number;
	ir_vreg address;
	int foldable;

	func = isel->func;
	register_total = (size_t)func->vreg_count + 1;
	block_count = ir_block_count(func);

	/* Computes flat instruction indices for per-instruction analysis tables. */
	isel->block_inst_base = zc_arena_alloc(isel->arena, ((size_t)block_count + 1) * sizeof(uint32_t), sizeof(uint32_t));
	total_insts = 0;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		isel->block_inst_base[block_number] = total_insts;
		total_insts += ir_inst_count(ir_block_at(func, block_number));
	}
	isel->block_inst_base[block_count] = total_insts;

	/* Makes the tables indexed by IR register and flat instruction index. */
	isel->use_count = zc_arena_alloc(isel->arena, register_total * sizeof(unsigned), sizeof(unsigned));
	isel->folded_address = zc_arena_alloc(isel->arena, register_total * sizeof(const struct ir_inst *), sizeof(const struct ir_inst *));
	definition_count = zc_arena_alloc(isel->arena, register_total * sizeof(unsigned), sizeof(unsigned));
	isel->def_count = definition_count;
	definition = zc_arena_alloc(isel->arena, register_total * sizeof(const struct ir_inst *), sizeof(const struct ir_inst *));
	definition_block = zc_arena_alloc(isel->arena, register_total * sizeof(uint32_t), sizeof(uint32_t));
	definition_pos = zc_arena_alloc(isel->arena, register_total * sizeof(uint32_t), sizeof(uint32_t));
	memset(isel->use_count, 0, register_total * sizeof(unsigned));
	memset(isel->folded_address, 0, register_total * sizeof(const struct ir_inst *));
	memset(definition_count, 0, register_total * sizeof(unsigned));
	memset(definition, 0, register_total * sizeof(const struct ir_inst *));
	memset(definition_block, 0, register_total * sizeof(uint32_t));
	memset(definition_pos, 0, register_total * sizeof(uint32_t));
	if (total_insts != 0) {
		isel->mem_form = zc_arena_alloc(isel->arena, total_insts * sizeof(struct cg_mem_form), sizeof(int64_t));
		isel->folded_inst = zc_arena_alloc(isel->arena, total_insts * sizeof(unsigned char), sizeof(unsigned char));
		isel->alu_mod_kind = zc_arena_alloc(isel->arena, total_insts * sizeof(unsigned char), sizeof(unsigned char));
		isel->alu_mod_shift = zc_arena_alloc(isel->arena, total_insts * sizeof(unsigned char), sizeof(unsigned char));
		isel->alu_mod_rhs = zc_arena_alloc(isel->arena, total_insts * sizeof(ir_vreg), sizeof(ir_vreg));
		isel->alu_swap = zc_arena_alloc(isel->arena, total_insts * sizeof(unsigned char), sizeof(unsigned char));
		memset(isel->mem_form, 0, total_insts * sizeof(struct cg_mem_form));
		memset(isel->folded_inst, 0, total_insts * sizeof(unsigned char));
		memset(isel->alu_mod_kind, 0, total_insts * sizeof(unsigned char));
		memset(isel->alu_mod_shift, 0, total_insts * sizeof(unsigned char));
		memset(isel->alu_mod_rhs, 0, total_insts * sizeof(ir_vreg));
		memset(isel->alu_swap, 0, total_insts * sizeof(unsigned char));
	}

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
				a64_note_use(isel->use_count, &inst->a[operand_number]);

			/* A call also reads its callee, its arguments and the address its result goes to. */
			if (inst->op == IR_CALL) {
				a64_note_use(isel->use_count, &inst->call->callee);
				a64_note_use(isel->use_count, &inst->call->ret_address);
				for (number = 0;
				     number < inst->call->arg_count;
				     number++)
					a64_note_use(isel->use_count, &inst->call->args[number].value);
			}

			/* An inline assembly statement reads every operand it has, the address of an output slot included. */
			if (inst->op == IR_ASM && inst->inline_asm != NULL) {
				for (number = 0;
				     number < inst->inline_asm->operand_count;
				     number++)
					a64_note_use(isel->use_count, &inst->inline_asm->operands[number].value);
			}

			/* Remembers where the register is defined. */
			if (inst->result != 0) {
				definition_count[inst->result]++;
				definition[inst->result] = inst;
				definition_block[inst->result] = block_number;
				definition_pos[inst->result] = inst_number;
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

			foldable = a64_foldable_slot_address(definition[address]);
			if (foldable)
				isel->folded_address[address] = definition[address];
		}
	}

	/* Recognizes indexed and extended memory addressing forms when the address pass is active. */
	if ((func->passes & IR_PASS_ADDRESS) != 0 && total_insts != 0)
		cg_address_find(func, isel->block_inst_base, definition_count, definition, definition_block, definition_pos, isel->use_count, isel->mem_form, isel->folded_inst, a64_address_allows, NULL);

	/* Folds single-use shifts and extensions into ALU second operands when fold-load is active. */
	if ((func->passes & IR_PASS_FOLD_LOAD) != 0 && total_insts != 0)
		a64_find_folded_alu(isel, definition_count, definition, definition_block, definition_pos);
}

/*
 * Reports whether arm64 accepts (access_type, scale, extend, disp) in one register-offset memory operand.
 *
 * Values referenced: [ARMARM] "LDR (register)" and "STR (register)" (offset 0 only; index shift is 0 or log2(access size); optional 32-bit uxtw or sxtw).
 */
static int
a64_address_allows(
	enum ir_type access_type,
	unsigned scale,
	unsigned extend,
	int64_t disp,
	void *ctx)
{
	unsigned size;

	ZC_UNUSED_PARAMETER(ctx);

	if (disp != 0)
		return 0;

	if (access_type == IR_F80 || access_type == IR_F128)
		return 0;

	size = ir_type_size(access_type);
	if (scale != 1 && scale != size)
		return 0;

	if (extend != CG_MEM_EXT_NONE && extend != CG_MEM_EXT_SXTW && extend != CG_MEM_EXT_UXTW)
		return 0;

	return 1;
}

/* Tells whether any instruction in block from start_pos up to (not including) end_pos defines vreg. */
static int
a64_alu_has_redef(
	const struct ir_block *block,
	uint32_t start_pos,
	uint32_t end_pos,
	ir_vreg vreg)
{
	uint32_t pos;

	for (pos = start_pos;
	     pos < end_pos;
	     pos++) {
		if (ir_inst_at(block, pos)->result == vreg)
			return 1;
	}

	return 0;
}

/* Matches cand_rhs as a single-use SHL or I64 SEXT/ZEXT I32 eligible to fold into use_inst's second operand. */
static int
a64_match_alu_mod(
	const struct a64_isel *isel,
	const unsigned *definition_count,
	const struct ir_inst *const *definition,
	const uint32_t *definition_block,
	const uint32_t *definition_pos,
	uint32_t block_number,
	uint32_t use_pos,
	const struct ir_inst *use_inst,
	ir_vreg cand_rhs,
	unsigned *mod_kind_out,
	unsigned *mod_shift_out,
	ir_vreg *rhs_vreg_out,
	uint32_t *src_id_out)
{
	const struct ir_block *block;
	const struct ir_inst *def_inst;
	uint32_t def_pos;
	uint32_t def_id;
	ir_vreg src_vreg;
	unsigned bits;
	uint64_t shift_amt;

	if (definition_count[cand_rhs] != 1 || isel->use_count[cand_rhs] != 1)
		return 0;

	if (definition_block[cand_rhs] != block_number)
		return 0;

	def_pos = definition_pos[cand_rhs];
	if (def_pos >= use_pos)
		return 0;

	def_id = isel->block_inst_base[block_number] + def_pos;
	if (isel->folded_inst[def_id] != 0)
		return 0;

	def_inst = definition[cand_rhs];
	if (def_inst == NULL)
		return 0;

	block = ir_block_at(isel->func, block_number);
	bits = (a64_reg_size(use_inst->type) == 8) ? 64U : 32U;

	/* Matches ADD/SUB/AND/ORR/EOR x, y, z, lsl #n for a single-use constant SHL. */
	if (def_inst->op == IR_SHL &&
	    def_inst->type == use_inst->type &&
	    def_inst->a[0].kind == IR_OPD_VREG &&
	    def_inst->a[1].kind == IR_OPD_IMM) {
		shift_amt = def_inst->a[1].u.imm;
		src_vreg = def_inst->a[0].u.vreg;
		if (shift_amt > 0 && shift_amt < bits && src_vreg != cand_rhs &&
		    !a64_alu_has_redef(block, def_pos + 1, use_pos, src_vreg)) {
			*mod_kind_out = 1;
			*mod_shift_out = (unsigned)shift_amt;
			*rhs_vreg_out = src_vreg;
			*src_id_out = def_id;
			return 1;
		}
	}

	/* Matches ADD/SUB x, y, w, sxtw|uxtw for a single-use I64 SEXT/ZEXT of an I32 register. */
	if ((use_inst->op == IR_ADD || use_inst->op == IR_SUB) &&
	    use_inst->type == IR_I64 &&
	    (def_inst->op == IR_SEXT || def_inst->op == IR_ZEXT) &&
	    def_inst->type == IR_I64 &&
	    def_inst->from_type == IR_I32 &&
	    def_inst->a[0].kind == IR_OPD_VREG) {
		src_vreg = def_inst->a[0].u.vreg;
		if (src_vreg != cand_rhs &&
		    !a64_alu_has_redef(block, def_pos + 1, use_pos, src_vreg)) {
			*mod_kind_out = (def_inst->op == IR_SEXT) ? 2U : 3U;
			*mod_shift_out = 0;
			*rhs_vreg_out = src_vreg;
			*src_id_out = def_id;
			return 1;
		}
	}

	return 0;
}

/* Finds single-use SHL and SEXT/ZEXT operands that fold into ADD/SUB/AND/ORR/EOR within a block. */
static void
a64_find_folded_alu(
	struct a64_isel *isel,
	const unsigned *definition_count,
	const struct ir_inst *const *definition,
	const uint32_t *definition_block,
	const uint32_t *definition_pos)
{
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t pos;
	uint32_t inst_id;
	uint32_t src_id;
	ir_vreg cand_rhs;
	ir_vreg rhs_vreg;
	unsigned mod_kind;
	unsigned mod_shift;
	unsigned char swap;
	int matched;

	func = isel->func;
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (pos = 0;
		     pos < inst_count;
		     pos++) {
			inst_id = isel->block_inst_base[block_number] + pos;
			if (isel->folded_inst[inst_id] != 0)
				continue;

			inst = ir_inst_at(block, pos);
			if (inst->op != IR_ADD && inst->op != IR_SUB &&
			    inst->op != IR_AND && inst->op != IR_OR && inst->op != IR_XOR)
				continue;

			if (inst->a[0].kind != IR_OPD_VREG || inst->a[1].kind != IR_OPD_VREG)
				continue;

			mod_kind = 0;
			mod_shift = 0;
			rhs_vreg = 0;
			src_id = 0;
			swap = 0;
			cand_rhs = inst->a[1].u.vreg;
			matched = a64_match_alu_mod(isel, definition_count, definition, definition_block, definition_pos, block_number, pos, inst, cand_rhs, &mod_kind, &mod_shift, &rhs_vreg, &src_id);
			if (!matched && inst->op != IR_SUB) {
				cand_rhs = inst->a[0].u.vreg;
				matched = a64_match_alu_mod(isel, definition_count, definition, definition_block, definition_pos, block_number, pos, inst, cand_rhs, &mod_kind, &mod_shift, &rhs_vreg, &src_id);
				if (matched)
					swap = 1;
			}

			if (!matched)
				continue;

			isel->folded_inst[src_id] = 1;
			isel->alu_mod_kind[inst_id] = (unsigned char)mod_kind;
			isel->alu_mod_shift[inst_id] = (unsigned char)mod_shift;
			isel->alu_mod_rhs[inst_id] = rhs_vreg;
			isel->alu_swap[inst_id] = swap;
			isel->use_count[cand_rhs]--;
			isel->use_count[rhs_vreg]++;
		}
	}
}

/* Gives every IR register a virtual register of its class, or a slot for long double, and every IR slot a machine slot. */
static void
a64_map_registers(
	struct a64_isel *isel)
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
			isel->vreg_map[register_number] = cg_vreg_new(isel->out, A64_CLASS_GPR);
			break;

		case IR_F32:
		case IR_F64:
			isel->vreg_map[register_number] = cg_vreg_new(isel->out, A64_CLASS_FPR);
			break;

		case IR_F128:
			/* A long double never lives in a register: it has 16 bytes of frame. */
			isel->f128_slot[register_number] = (int32_t)cg_slot_new(isel->out, 16, 16);
			break;

		default:
			zc_internal_error(__FILE__, __LINE__, "register of a type arm64 has no register for");
			break;
		}
	}
}

/* Returns the machine slot that stands for the first stacked argument, making it the first time it is needed. */
static int32_t
a64_entry_args_slot(
	struct a64_isel *isel)
{
	/* The slot has no size; the frame layout puts it where the caller's stacked arguments begin. */
	if (isel->entry_args_slot < 0)
		isel->entry_args_slot = (int32_t)cg_slot_new(isel->out, 0, 16);

	/* Succeeded: the slot of the first stacked argument. */
	return isel->entry_args_slot;
}

/* Lowers the entry: parameters from their ABI locations, the variadic save areas. */
static void
a64_lower_entry(
	struct a64_isel *isel)
{
	int is_float;
	const struct ir_func *func;
	const struct ir_param *param;
	const struct a64_arg_loc *loc;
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
	unsigned size;
	int32_t slot;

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
	}

	a64_layout_call(count, types, (const struct ir_agg *const *)aggs, func->ret_type, func->ret_agg, isel->arena, &isel->params);

	/* A result in memory comes with its address in x8; keep it for the return. */
	if (isel->params.ret.indirect_result) {
		isel->indirect_result = a64_new_register(isel, A64_CLASS_GPR);
		a64_emit2(isel, A64_MOV, cg_opd_reg(isel->indirect_result, 8), cg_opd_reg(A64_X8, 8));
	}

	/* A variadic function saves every argument register in two save areas, so that va_arg finds the unnamed arguments there. */
	if (func->variadic) {
		isel->gr_save_slot = (int32_t)cg_slot_new(isel->out, A64_GR_SAVE_SIZE, 16);
		for (number = 0;
		     number < 8;
		     number++)
			a64_emit2(isel, A64_STR, cg_opd_reg(a64_gpr_argument_registers[number], 8), cg_opd_slot((uint32_t)isel->gr_save_slot, 8 * (int64_t)number, 8));

		if ((isel->module->features & ZC_FEAT_GENERAL_REGS_ONLY) == 0)
			isel->vr_save_slot = (int32_t)cg_slot_new(isel->out, A64_VR_SAVE_SIZE, 16);
		for (number = 0;
		     number < 8 && isel->vr_save_slot >= 0;
		     number++)
			a64_emit2(isel, A64_STR_FP, cg_opd_reg(a64_fpr_argument_registers[number], 16), cg_opd_slot((uint32_t)isel->vr_save_slot, 16 * (int64_t)number, 16));
	}

	/*
	 * Every parameter that arrives in a register is taken out of it first, in
	 * one pass without calls, since the copy of a large aggregate calls memcpy
	 * and that destroys the argument registers still to be read.
	 */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		loc = &isel->params.args[number];
		is_float = ir_type_is_float(param->type);
		pointers[number] = CG_REG_NONE;

		/* An empty aggregate has nothing to copy, and what is on the stack waits for the second pass. */
		if (loc->cls.kind == A64_ARG_NONE || loc->on_stack)
			continue;

		if (param->type == IR_BLK) {
			if (loc->by_reference) {
				/* A large aggregate arrives as a pointer to the caller's copy; the pointer waits in a virtual register. */
				pointers[number] = a64_new_register(isel, A64_CLASS_GPR);
				a64_emit2(isel, A64_MOV, cg_opd_reg(pointers[number], 8), cg_opd_reg(loc->parts[0].reg, 8));
			} else {
				/* An aggregate in registers is rebuilt in its slot. */
				object = cg_opd_slot(param->slot, 0, 8);
				for (part_number = 0;
				     part_number < loc->part_count;
				     part_number++)
					a64_store_part(isel, &object, &loc->parts[part_number], loc->parts[part_number].reg);
			}
		} else if (param->type == IR_F128) {
			/* A long double parameter is kept in its slot. */
			destination = cg_opd_slot((uint32_t)isel->f128_slot[param->vreg], 0, 16);
			a64_emit2(isel, A64_STR_FP, cg_opd_reg(loc->parts[0].reg, 16), destination);
		} else if (is_float) {
			/* A floating-point scalar in a V register is copied to its virtual register. */
			size = ir_type_size(param->type);
			a64_emit2(isel, A64_FMOV, cg_opd_reg(isel->vreg_map[param->vreg], size), cg_opd_reg(loc->parts[0].reg, size));
		} else {
			/* An integer in an x register is copied to its virtual register. */
			size = a64_reg_size(param->type);
			a64_emit2(isel, A64_MOV, cg_opd_reg(isel->vreg_map[param->vreg], size), cg_opd_reg(loc->parts[0].reg, size));
		}
	}

	/* Then what the caller left on the stack, and the copies of aggregates that came by address. */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		loc = &isel->params.args[number];
		is_float = ir_type_is_float(param->type);

		/* A parameter that takes no register and no stack (an empty aggregate) has nothing to copy; one wholly in registers is done. */
		if (loc->cls.kind == A64_ARG_NONE)
			continue;

		if (!loc->on_stack && !(param->type == IR_BLK && loc->by_reference))
			continue;

		/* The stacked arguments of the caller start at the slot that stands for them. */
		if (loc->on_stack) {
			slot = a64_entry_args_slot(isel);
			source = cg_opd_slot((uint32_t)slot, (int64_t)loc->stack_offset, 8);
		}

		if (param->type == IR_BLK) {
			/* An aggregate parameter is rebuilt in its slot. */
			object = cg_opd_slot(param->slot, 0, 8);
			if (loc->by_reference) {
				/* The caller's copy is copied again, from the pointer kept above or the one on the stack. */
				pointer = pointers[number];
				if (loc->on_stack) {
					pointer = a64_new_register(isel, A64_CLASS_GPR);
					a64_emit2(isel, A64_LDR, cg_opd_reg(pointer, 8), source);
				}

				source = cg_opd_mem(pointer, CG_REG_NONE, 1, 0, 8);
			}

			a64_copy_memory(isel, &object, &source, param->agg->size);
		} else if (param->type == IR_F128) {
			/* A long double parameter is kept in its slot. */
			destination = cg_opd_slot((uint32_t)isel->f128_slot[param->vreg], 0, 16);
			a64_copy_memory(isel, &destination, &source, 16);
		} else {
			/* A scalar that did not fit in a register is loaded from the stack. */
			size = ir_type_size(param->type);
			source.size = size;
			if (is_float)
				a64_emit2(isel, A64_LDR_FP, cg_opd_reg(isel->vreg_map[param->vreg], size), source);
			else
				a64_emit2(isel, A64_LDR, cg_opd_reg(isel->vreg_map[param->vreg], a64_reg_size(param->type)), source);
		}
	}

	/* Goes on to the first IR block. */
	a64_emit1(isel, A64_B, cg_opd_block(isel->block_base));
}

/* Lowers one IR block. */
static void
a64_lower_block(
	struct a64_isel *isel,
	const struct ir_block *block)
{
	const struct ir_inst *inst;
	const struct ir_inst *next;
	const struct ir_inst *third;
	const struct ir_operand *tb_val;
	unsigned tb_bit;
	uint32_t tb_opcode;
	uint32_t inst_count;
	uint32_t inst_number;
	int fused;

	/* The instructions of this block go to its machine block. */
	isel->current = a64_ir_block(isel, block->index);
	inst_count = ir_inst_count(block);

	/* Lowers the instructions in order; a comparison that fuses with the branch after it takes the branch with it. */
	for (inst_number = 0;
	     inst_number < inst_count;
	     inst_number++) {
		isel->current_inst_id = isel->block_inst_base[block->index] + inst_number;
		if (isel->folded_inst != NULL && isel->folded_inst[isel->current_inst_id] != 0)
			continue;

		inst = ir_inst_at(block, inst_number);
		next = NULL;
		if (inst_number + 1 < inst_count)
			next = ir_inst_at(block, inst_number + 1);

		third = NULL;
		if (inst_number + 2 < inst_count)
			third = ir_inst_at(block, inst_number + 2);

		/* Fuses (x & 2^k) == 0 / != 0 immediately before a conditional branch into TBZ / TBNZ. */
		if (a64_test_branch_and_fused(isel, inst, next, third, &tb_val, &tb_bit, &tb_opcode)) {
			a64_lower_test_branch_and(isel, tb_val, inst->type, tb_bit, tb_opcode, third);
			inst_number += 2;
			continue;
		}

		a64_lower_inst(isel, inst, next);

		fused = a64_branch_fused(isel, inst, next);
		if (!fused)
			fused = a64_load_extend_fused(isel, inst, next);

		if (fused)
			inst_number++;
	}
}

/*
 * Tells whether a comparison and the conditional branch after it become one
 * compare and branch: the comparison's result is read only by that branch.
 */
int
a64_branch_fused(
	const struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	/* Only a comparison starts a fused pair. */
	if (inst->op != IR_ICMP && inst->op != IR_FCMP)
		return 0;

	/* The next instruction must be the conditional branch of this block. */
	if (next == NULL || next->op != IR_CBR)
		return 0;

	/* The branch must test the comparison's result, and nothing else may read it. */
	if (next->a[0].kind != IR_OPD_VREG || next->a[0].u.vreg != inst->result)
		return 0;

	if (isel->use_count[inst->result] != 1)
		return 0;

	/* Succeeded: the pair is lowered together. */
	return 1;
}

/* Lowers one IR instruction, fusing it with the next one when they combine. */
static void
a64_lower_inst(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	int is_float;
	const struct ir_inst *branch;
	struct cg_operand destination_list;
	struct cg_operand source_list;
	cg_reg result;
	int fused;

	/* Whether the instruction works on a floating-point value, which another file lowers. */
	is_float = ir_type_is_float(inst->type);

	/* Lowers the instruction by its operation. */
	switch (inst->op) {
	case IR_COPY:
		if (is_float)
			a64_fp_lower(isel, inst, next);
		else
			a64_lower_copy(isel, inst);
		break;

	case IR_CONST:
		if (is_float)
			a64_fp_lower(isel, inst, next);
		else
			a64_lower_constant(isel, inst);
		break;

	case IR_SLOTADDR:
		/* A slot address that is folded into its one access needs no instruction. */
		if (isel->folded_address[inst->result] == inst)
			break;

		result = isel->vreg_map[inst->result];
		a64_emit2(isel, A64_ADD, cg_opd_reg(result, 8), cg_opd_slot(inst->slot, 0, 8));
		break;

	case IR_GLOBALADDR:
		result = isel->vreg_map[inst->result];
		a64_lower_global_address(isel, result, inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
		break;

	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_MULHU:
	case IR_MULHS:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
		a64_lower_binary(isel, inst);
		break;

	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
		a64_lower_division(isel, inst);
		break;

	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
	case IR_ROTL:
		a64_lower_shift(isel, inst);
		break;

	case IR_NEG:
	case IR_NOT:
		a64_lower_unary(isel, inst);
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
		a64_fp_lower(isel, inst, next);
		break;

	case IR_ICMP:
		/* A comparison that feeds the branch after it is lowered with it. */
		branch = NULL;
		fused = a64_branch_fused(isel, inst, next);
		if (fused)
			branch = next;

		a64_lower_icmp(isel, inst, branch);
		break;

	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
		a64_lower_int_conversion(isel, inst);
		break;

	case IR_LOAD:
		if (is_float)
			a64_fp_lower(isel, inst, next);
		else if (a64_load_extend_fused(isel, inst, next))
			a64_lower_load_extend(isel, inst, next);
		else
			a64_lower_load(isel, inst);
		break;

	case IR_STORE:
		if (is_float)
			a64_fp_lower(isel, inst, next);
		else
			a64_lower_store(isel, inst);
		break;

	case IR_MEMCPY:
		a64_lower_memcpy(isel, &inst->a[0], &inst->a[1], inst->size, inst->align);
		break;

	case IR_MEMSET:
		a64_lower_memset(isel, &inst->a[0], &inst->a[1], inst->size, inst->align);
		break;

	case IR_ALLOCA:
		a64_lower_alloca(isel, inst);
		break;

	case IR_STACKSAVE:
		a64_lower_stacksave(isel, inst);
		break;

	case IR_FRAMEADDR:
		/* x29 is the frame pointer of every function. */
		a64_emit2(isel, A64_MOV, cg_opd_reg(isel->vreg_map[inst->result], 8), cg_opd_reg(A64_X29, 8));
		break;

	case IR_RETADDR:
		/* The frame record holds x30 just above x29. */
		a64_emit2(isel, A64_LDR, cg_opd_reg(isel->vreg_map[inst->result], 8), cg_opd_mem(A64_X29, CG_REG_NONE, 1, 8, 8));
		break;

	case IR_STACKRESTORE:
		a64_lower_stackrestore(isel, inst);
		break;

	case IR_ATOMIC_LOAD:
		a64_lower_atomic_load(isel, inst);
		break;

	case IR_ATOMIC_STORE:
		a64_lower_atomic_store(isel, inst);
		break;

	case IR_ATOMIC_RMW:
		a64_lower_atomic_rmw(isel, inst);
		break;

	case IR_CMPXCHG:
		a64_lower_cmpxchg(isel, inst);
		break;

	case IR_FENCE:
		a64_lower_fence(isel, inst);
		break;

	case IR_CALL:
		a64_lower_call(isel, inst);
		break;

	case IR_ASM:
		a64_lower_asm(isel, inst);
		break;

	case IR_VASTART:
		a64_lower_vastart(isel, inst);
		break;

	case IR_VAARG:
		a64_lower_vaarg(isel, inst);
		break;

	case IR_VACOPY:
		/* A va_list is 32 bytes, copied through a general register. */
		destination_list = a64_address(isel, &inst->a[0], 0, 8);
		source_list = a64_address(isel, &inst->a[1], 0, 8);
		a64_copy_memory(isel, &destination_list, &source_list, A64_VA_LIST_SIZE);
		break;

	case IR_VAEND:
		/* Ending a va_list needs no code. */
		break;

	case IR_BR:
	case IR_CBR:
		a64_lower_branch(isel, inst);
		break;

	case IR_SWITCH:
		a64_lower_switch(isel, inst);
		break;

	case IR_RET:
		a64_lower_return(isel, inst);
		break;

	case IR_UNREACHABLE:
		/* Nothing can reach here; a branch to itself keeps the block well formed, after the trap when there is one. */
		if ((inst->flags & IR_FLAG_TRAP) != 0)
			a64_append(isel, A64_TRAP, 0);

		a64_emit1(isel, A64_B, cg_opd_block(isel->current));
		break;

	default:
		zc_error(isel->diag, &inst->loc, "arm64 cannot lower the operation %s", ir_op_name(inst->op));
		break;
	}
}

/* Makes a new virtual register of a class. */
cg_reg
a64_new_register(
	struct a64_isel *isel,
	unsigned reg_class)
{
	cg_reg reg;

	/* Asks the function for the register. */
	reg = cg_vreg_new(isel->out, reg_class);

	/* Succeeded: the new register. */
	return reg;
}

/* Appends an instruction to the block being lowered. */
static struct cg_inst *
a64_append(
	struct a64_isel *isel,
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

/* Appends an instruction of one operand. */
void
a64_emit1(
	struct a64_isel *isel,
	uint32_t opcode,
	struct cg_operand first)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operand. */
	inst = a64_append(isel, opcode, 1);
	inst->op[0] = first;
}

/* Appends an instruction of two operands. */
void
a64_emit2(
	struct a64_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = a64_append(isel, opcode, 2);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Appends an instruction of three operands. */
void
a64_emit3(
	struct a64_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = a64_append(isel, opcode, 3);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Appends an empty machine block and returns its number. */
static uint32_t
a64_new_block(
	struct a64_isel *isel)
{
	struct cg_block *block;

	/* Asks the function for the block. */
	block = cg_block_new(isel->out);

	/* Succeeded: the number of the new block. */
	return block->index;
}

/* Returns the machine block of an IR block. */
uint32_t
a64_ir_block(
	const struct a64_isel *isel,
	uint32_t block)
{
	/* The entry block comes first, so every IR block moves up by the base. */
	return block + isel->block_base;
}

/* Returns the size of the register operand that holds a value of an integer type: 8 for 64 bits, 4 for the narrower ones. */
unsigned
a64_reg_size(
	enum ir_type type)
{
	/* Only a 64-bit value needs an x register. */
	if (type == IR_I64)
		return 8;

	/* Succeeded: a w register holds the narrower ones. */
	return 4;
}

/* Returns the mask of the bits a value of an integer type uses. */
uint64_t
a64_type_mask(
	enum ir_type type)
{
	unsigned size;

	size = ir_type_size(type);

	/* A full-width value uses every bit. */
	if (size >= 8)
		return ~(uint64_t)0;

	/* Succeeded: the low bits the type has. */
	return ((uint64_t)1 << (size * 8)) - 1;
}

/* Returns a value of bytes bytes as a signed 64-bit number. */
static int64_t
a64_sign_extend(
	uint64_t value,
	unsigned bytes)
{
	uint64_t sign_bit;

	/* A 64-bit value is its own signed value. */
	if (bytes >= 8)
		return (int64_t)value;

	/* Keeps the low bits, and takes the top one as the sign. */
	value &= ((uint64_t)1 << (bytes * 8)) - 1;
	sign_bit = (uint64_t)1 << (bytes * 8 - 1);
	if ((value & sign_bit) != 0)
		return (int64_t)value - (int64_t)((uint64_t)1 << (bytes * 8));

	/* Succeeded: a nonnegative value. */
	return (int64_t)value;
}

/*
 * Tells whether a load or store of size bytes can take a displacement in its own form.
 *
 * Values referenced: [ARMARM] "LDR (immediate)" and "LDUR": an unsigned 12-bit offset scaled by the
 * access size, or a signed 9-bit unscaled offset.
 */
static int
a64_displacement_fits(
	int64_t disp,
	unsigned size)
{
	/* A small offset of either sign takes the unscaled form. */
	if (disp >= -256 && disp <= 255)
		return 1;

	/* A larger one must be a multiple of the access size within twelve bits of it. */
	if (disp < 0)
		return 0;

	if ((disp % (int64_t)size) != 0)
		return 0;

	if (disp / (int64_t)size > 4095)
		return 0;

	/* Succeeded: the scaled form holds it. */
	return 1;
}

/* Returns a memory operand base + disp that its access can encode, adding the displacement to the base in a register when it cannot. */
static struct cg_operand
a64_memory_base(
	struct a64_isel *isel,
	cg_reg base,
	int64_t disp,
	unsigned size)
{
	cg_reg address;
	int fits;

	/* A displacement the access holds is used as it is. */
	fits = a64_displacement_fits(disp, size);
	if (fits)
		return cg_opd_mem(base, CG_REG_NONE, 1, disp, size);

	/* Any other displacement is added to the base first. */
	address = a64_new_register(isel, A64_CLASS_GPR);
	a64_add_constant(isel, address, base, disp);

	/* Succeeded: the access goes through the new address. */
	return cg_opd_mem(address, CG_REG_NONE, 1, 0, size);
}

/* Returns a memory operand moved by extra bytes and accessing size bytes; a frame slot is left to the frame layout. */
struct cg_operand
a64_memory_at(
	struct a64_isel *isel,
	const struct cg_operand *memory,
	int64_t extra,
	unsigned size)
{
	struct cg_operand moved;

	/* A frame slot's displacement is resolved after the frame is laid out. */
	if (memory->u.mem.slot >= 0) {
		moved = *memory;
		moved.size = size;
		moved.u.mem.disp += extra;
		return moved;
	}

	/* Anything else is a register and a displacement the access must hold. */
	moved = a64_memory_base(isel, memory->u.mem.base, memory->u.mem.disp + extra, size);
	return moved;
}

/* Returns a register holding the address of a memory operand. */
static cg_reg
a64_memory_address(
	struct a64_isel *isel,
	const struct cg_operand *memory)
{
	int is_virtual;
	cg_reg address;

	/* The address of a frame slot is made by the frame layout. */
	if (memory->u.mem.slot >= 0) {
		address = a64_new_register(isel, A64_CLASS_GPR);
		a64_emit2(isel, A64_ADD, cg_opd_reg(address, 8), cg_opd_slot((uint32_t)memory->u.mem.slot, memory->u.mem.disp, 8));
		return address;
	}

	/* A register with no displacement is the address itself. */
	is_virtual = cg_reg_is_virtual(memory->u.mem.base);
	if (memory->u.mem.disp == 0 && is_virtual)
		return memory->u.mem.base;

	/* Anything else is the base plus the displacement. */
	address = a64_new_register(isel, A64_CLASS_GPR);
	a64_add_constant(isel, address, memory->u.mem.base, memory->u.mem.disp);

	/* Succeeded: the register holding the address. */
	return address;
}

/* Sets dst to src plus a constant, with an immediate when the constant is one. */
static void
a64_add_constant(
	struct a64_isel *isel,
	cg_reg dst,
	cg_reg src,
	int64_t value)
{
	cg_reg constant;
	uint64_t negated;
	unsigned imm12;
	unsigned shift12;
	int encodable;

	/* Adding nothing is a copy. */
	if (value == 0) {
		a64_emit2(isel, A64_MOV, cg_opd_reg(dst, 8), cg_opd_reg(src, 8));
		return;
	}

	/* A positive constant that an add holds. */
	if (value > 0) {
		encodable = a64_add_immediate((uint64_t)value, &imm12, &shift12);
		if (encodable) {
			a64_emit3(isel, A64_ADD, cg_opd_reg(dst, 8), cg_opd_reg(src, 8), cg_opd_imm(value, 8));
			return;
		}
	}

	/* A negative constant whose magnitude a subtract holds. */
	if (value < 0) {
		negated = (uint64_t)0 - (uint64_t)value;
		encodable = a64_add_immediate(negated, &imm12, &shift12);
		if (encodable) {
			a64_emit3(isel, A64_SUB, cg_opd_reg(dst, 8), cg_opd_reg(src, 8), cg_opd_imm((int64_t)negated, 8));
			return;
		}
	}

	/* Any other constant is made in a register first. */
	constant = a64_new_register(isel, A64_CLASS_GPR);
	a64_move_constant(isel, constant, (uint64_t)value, 8);
	a64_emit3(isel, A64_ADD, cg_opd_reg(dst, 8), cg_opd_reg(src, 8), cg_opd_reg(constant, 8));
}

/*
 * Moves a constant into a register: the first rule that holds of one MOVZ, one
 * MOVN, a logical immediate, then MOVN or MOVZ followed by MOVK for the rest.
 *
 * Values referenced: [ARMARM] "MOVZ", "MOVN", "MOVK" (16-bit chunks, lsl 0/16/32/48) and "ORR
 * (immediate)" with the bitmask immediates.
 */
void
a64_move_constant(
	struct a64_isel *isel,
	cg_reg dst,
	uint64_t value,
	unsigned size)
{
	uint64_t mask;
	uint64_t inverse;
	unsigned chunk_count;
	unsigned width;
	unsigned chunks[4];
	unsigned inverse_chunks[4];
	unsigned zero_count;
	unsigned ones_count;
	unsigned nonzero_chunks;
	unsigned first;
	unsigned number;
	unsigned n;
	unsigned immr;
	unsigned imms;
	int encodable;

	/* A 32-bit move sees only the low 32 bits. */
	width = 64;
	chunk_count = 4;
	mask = ~(uint64_t)0;
	if (size == 4) {
		width = 32;
		chunk_count = 2;
		mask = 0xffffffffU;
	}

	value &= mask;
	inverse = ~value & mask;

	/* Splits the value and its inverse into 16-bit chunks, lowest first. */
	zero_count = 0;
	ones_count = 0;
	nonzero_chunks = 0;
	for (number = 0;
	     number < chunk_count;
	     number++) {
		chunks[number] = (unsigned)((value >> (16 * number)) & 0xffffU);
		inverse_chunks[number] = (unsigned)((inverse >> (16 * number)) & 0xffffU);
		if (chunks[number] == 0)
			zero_count++;
		else
			nonzero_chunks++;

		if (chunks[number] == 0xffffU)
			ones_count++;
	}

	/* A value with at most one nonzero chunk is one MOVZ. */
	if (nonzero_chunks <= 1) {
		first = 0;
		for (number = 0;
		     number < chunk_count;
		     number++) {
			if (chunks[number] != 0)
				first = number;
		}

		a64_emit3(isel, A64_MOVZ, cg_opd_reg(dst, size), cg_opd_imm((int64_t)chunks[first], 4), cg_opd_imm((int64_t)(16 * first), 4));
		return;
	}

	/* A value whose inverse has one nonzero chunk is one MOVN. */
	nonzero_chunks = 0;
	first = 0;
	for (number = 0;
	     number < chunk_count;
	     number++) {
		if (inverse_chunks[number] != 0) {
			nonzero_chunks++;
			first = number;
		}
	}

	if (nonzero_chunks <= 1) {
		a64_emit3(isel, A64_MOVN, cg_opd_reg(dst, size), cg_opd_imm((int64_t)inverse_chunks[first], 4), cg_opd_imm((int64_t)(16 * first), 4));
		return;
	}

	/* A bit pattern that repeats runs of ones is one ORR with the zero register. */
	encodable = a64_logical_immediate(value, width, &n, &immr, &imms);
	if (encodable) {
		a64_emit2(isel, A64_ORR_IMM_ZR, cg_opd_reg(dst, size), cg_opd_imm((int64_t)value, size));
		return;
	}

	/* Mostly ones: starts from MOVN of the first chunk that is not all ones, and sets the others with MOVK. */
	if (ones_count > zero_count) {
		first = chunk_count;
		for (number = chunk_count;
		     number > 0;
		     number--) {
			if (chunks[number - 1] != 0xffffU)
				first = number - 1;
		}

		a64_emit3(isel, A64_MOVN, cg_opd_reg(dst, size), cg_opd_imm((int64_t)inverse_chunks[first], 4), cg_opd_imm((int64_t)(16 * first), 4));
		for (number = 0;
		     number < chunk_count;
		     number++) {
			if (number == first || chunks[number] == 0xffffU)
				continue;

			a64_emit3(isel, A64_MOVK, cg_opd_reg(dst, size), cg_opd_imm((int64_t)chunks[number], 4), cg_opd_imm((int64_t)(16 * number), 4));
		}

		return;
	}

	/* Otherwise: MOVZ of the first nonzero chunk, and MOVK for the other nonzero chunks. */
	first = chunk_count;
	for (number = chunk_count;
	     number > 0;
	     number--) {
		if (chunks[number - 1] != 0)
			first = number - 1;
	}

	a64_emit3(isel, A64_MOVZ, cg_opd_reg(dst, size), cg_opd_imm((int64_t)chunks[first], 4), cg_opd_imm((int64_t)(16 * first), 4));
	for (number = 0;
	     number < chunk_count;
	     number++) {
		if (number == first || chunks[number] == 0)
			continue;

		a64_emit3(isel, A64_MOVK, cg_opd_reg(dst, size), cg_opd_imm((int64_t)chunks[number], 4), cg_opd_imm((int64_t)(16 * number), 4));
	}
}

/* Returns the register of an IR value: a register as it is, a constant or a symbol address made in a new register. */
cg_reg
a64_value(
	struct a64_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	cg_reg reg;

	/* A register operand is already a register. */
	if (operand->kind == IR_OPD_VREG)
		return isel->vreg_map[operand->u.vreg];

	/* A constant is made in a new register. */
	if (operand->kind == IR_OPD_IMM) {
		reg = a64_new_register(isel, A64_CLASS_GPR);
		a64_move_constant(isel, reg, operand->u.imm & a64_type_mask(type), a64_reg_size(type));
		return reg;
	}

	/* The address of a symbol is made in a new register. */
	if (operand->kind == IR_OPD_GLOBAL) {
		reg = a64_new_register(isel, A64_CLASS_GPR);
		a64_lower_global_address(isel, reg, operand->u.global.symbol, operand->u.global.offset);
		return reg;
	}

	/* No other kind of operand is a value. */
	zc_internal_error(__FILE__, __LINE__, "operand that is not a value");
	return CG_REG_NONE;
}

/* Returns the memory operand of base plus offset for an access of access_size bytes. */
struct cg_operand
a64_address(
	struct a64_isel *isel,
	const struct ir_operand *base,
	int64_t offset,
	unsigned access_size)
{
	cg_reg reg;
	const struct ir_inst *folded;
	struct cg_operand memory;

	/* A register is the base; a slot address used only here is folded into the access. */
	if (base->kind == IR_OPD_VREG) {
		folded = isel->folded_address[base->u.vreg];
		if (folded != NULL) {
			memory = cg_opd_slot(folded->slot, offset, access_size);
			return memory;
		}

		memory = a64_memory_base(isel, isel->vreg_map[base->u.vreg], offset, access_size);
		return memory;
	}

	/* A constant address is made in a register, with the offset added in. */
	if (base->kind == IR_OPD_IMM) {
		reg = a64_new_register(isel, A64_CLASS_GPR);
		a64_move_constant(isel, reg, base->u.imm + (uint64_t)offset, 8);
		memory = cg_opd_mem(reg, CG_REG_NONE, 1, 0, access_size);
		return memory;
	}

	/* The address of a symbol is made in a register, and the access offset goes in the displacement. */
	if (base->kind == IR_OPD_GLOBAL) {
		reg = a64_new_register(isel, A64_CLASS_GPR);
		a64_lower_global_address(isel, reg, base->u.global.symbol, base->u.global.offset);
		memory = a64_memory_base(isel, reg, offset, access_size);
		return memory;
	}

	/* No other kind of operand is an address. */
	zc_internal_error(__FILE__, __LINE__, "operand that is not an address");
	return cg_opd_none();
}

/* Lowers the address of a symbol: adrp and add for local definitions, a GOT load otherwise. */
static void
a64_lower_global_address(
	struct a64_isel *isel,
	cg_reg result,
	uint32_t symbol,
	int64_t offset)
{
	const struct ir_symbol *definition;
	int local;

	/* A thread-local symbol is reached through the thread pointer. */
	definition = ir_symbol_at(isel->module, symbol);
	if (definition->thread_local) {
		a64_lower_tls_address(isel, result, symbol, offset);
		return;
	}

	/* A symbol bound in this module is an adrp and an add of the low twelve bits. */
	local = a64_symbol_is_local(isel->module, symbol);
	if (local) {
		a64_emit2(isel, A64_ADRP, cg_opd_reg(result, 8), cg_opd_sym(symbol + 1, offset, CG_REF_PCREL));
		a64_emit3(isel, A64_ADD_LO12, cg_opd_reg(result, 8), cg_opd_reg(result, 8), cg_opd_sym(symbol + 1, offset, CG_REF_PCREL));
		return;
	}

	/* Any other symbol's address is read from its GOT slot, and the offset is added to it. */
	a64_emit2(isel, A64_ADRP, cg_opd_reg(result, 8), cg_opd_sym(symbol + 1, 0, CG_REF_GOT));
	a64_emit3(isel, A64_LDR_GOT, cg_opd_reg(result, 8), cg_opd_reg(result, 8), cg_opd_sym(symbol + 1, 0, CG_REF_GOT));
	if (offset != 0)
		a64_add_constant(isel, result, result, offset);
}

/*
 * Tells whether a symbol is bound in this module.
 *
 * Such a symbol cannot be replaced by another module's definition, so its
 * address needs no GOT slot and a call to it needs no PLT entry.  A non-weak
 * undefined symbol with hidden or internal visibility must be defined in the
 * same linked output, so it needs no GOT slot either.
 */
static int
a64_symbol_is_local(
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

	/* An exported definition may be replaced at run time. */
	return 0;
}

/* Lowers a copy of an integer value. */
static void
a64_lower_copy(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	unsigned size;

	result = isel->vreg_map[inst->result];
	size = a64_reg_size(inst->type);

	/* A register is copied; with wide-copy the move spans all 64 bits so allocation may drop it. */
	if (inst->a[0].kind == IR_OPD_VREG) {
		if ((isel->func->passes & IR_PASS_WIDE_COPY) != 0)
			size = 8;

		source = isel->vreg_map[inst->a[0].u.vreg];
		a64_emit2(isel, A64_MOV, cg_opd_reg(result, size), cg_opd_reg(source, size));
	} else if (inst->a[0].kind == IR_OPD_IMM) {
		a64_move_constant(isel, result, inst->a[0].u.imm & a64_type_mask(inst->type), size);
	} else {
		a64_lower_global_address(isel, result, inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
	}
}

/* Lowers the constant of an integer type. */
static void
a64_lower_constant(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;

	/* Makes the constant in the result register. */
	result = isel->vreg_map[inst->result];
	a64_move_constant(isel, result, inst->imm_low & a64_type_mask(inst->type), a64_reg_size(inst->type));
}

/*
 * Lowers an addition, subtraction, product or bitwise operation.
 *
 * A constant operand that the instruction can hold is part of it; one that
 * it cannot is made in a register first.  A narrow operation works in a w
 * register and leaves the upper bits of its type undefined.
 */
static void
a64_lower_binary(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_operand *first;
	const struct ir_operand *second;
	cg_reg result;
	cg_reg left;
	cg_reg right;
	uint64_t bits;
	uint64_t negated;
	int64_t signed_value;
	unsigned size;
	unsigned width;
	unsigned imm12;
	unsigned shift12;
	unsigned n;
	unsigned immr;
	unsigned imms;
	uint32_t opcode;
	uint32_t other_opcode;
	int encodable;
	unsigned mod_kind;
	unsigned mod_shift;
	unsigned rhs_size;
	unsigned ext_mode;
	struct cg_inst *alu_inst;

	result = isel->vreg_map[inst->result];
	size = a64_reg_size(inst->type);
	first = &inst->a[0];
	second = &inst->a[1];

	/* The operations are commutative for the constant on the left of a sum or a bitwise operation. */
	if (first->kind == IR_OPD_IMM &&
	    second->kind == IR_OPD_VREG &&
	    (inst->op == IR_ADD || inst->op == IR_MUL || inst->op == IR_AND || inst->op == IR_OR || inst->op == IR_XOR)) {
		first = &inst->a[1];
		second = &inst->a[0];
	}

	left = a64_value(isel, first, inst->type);

	/* A product has no immediate form; small constant factors strength-reduce under fold-load. */
	if (inst->op == IR_MUL || inst->op == IR_MULHU || inst->op == IR_MULHS) {
		if (inst->op == IR_MUL &&
		    (isel->func->passes & IR_PASS_FOLD_LOAD) != 0 &&
		    second->kind == IR_OPD_IMM &&
		    a64_lower_mul_const(isel, result, left, inst->type, size, second->u.imm))
			return;

		right = a64_value(isel, second, inst->type);
		opcode = A64_MUL;
		if (inst->op == IR_MULHU)
			opcode = A64_UMULH;
		else if (inst->op == IR_MULHS)
			opcode = A64_SMULH;

		a64_emit3(isel, opcode, cg_opd_reg(result, size), cg_opd_reg(left, size), cg_opd_reg(right, size));
		return;
	}

	/* Folded shifted or extended second register operand (ADD/SUB/AND/ORR/EOR). */
	if (isel->alu_mod_kind != NULL && isel->alu_mod_kind[isel->current_inst_id] != 0) {
		mod_kind = isel->alu_mod_kind[isel->current_inst_id];
		mod_shift = isel->alu_mod_shift[isel->current_inst_id];
		if (isel->alu_swap[isel->current_inst_id] != 0)
			left = a64_value(isel, &inst->a[1], inst->type);
		else
			left = a64_value(isel, &inst->a[0], inst->type);

		right = isel->vreg_map[isel->alu_mod_rhs[isel->current_inst_id]];
		opcode = A64_ADD;
		if (inst->op == IR_SUB)
			opcode = A64_SUB;
		else if (inst->op == IR_AND)
			opcode = A64_AND;
		else if (inst->op == IR_OR)
			opcode = A64_ORR;
		else if (inst->op == IR_XOR)
			opcode = A64_EOR;

		rhs_size = (mod_kind >= 2U) ? 4U : size;
		ext_mode = CG_MEM_EXT_NONE;
		if (mod_kind == 2U)
			ext_mode = CG_MEM_EXT_SXTW;
		else if (mod_kind == 3U)
			ext_mode = CG_MEM_EXT_UXTW;

		alu_inst = a64_append(isel, opcode, 4);
		alu_inst->op[0] = cg_opd_reg(result, size);
		alu_inst->op[1] = cg_opd_reg(left, size);
		alu_inst->op[2] = cg_opd_reg(right, rhs_size);
		alu_inst->op[3] = cg_opd_imm((int64_t)mod_shift, ext_mode);
		return;
	}

	/* A sum or a difference with a constant takes an add-immediate of either sign. */
	if ((inst->op == IR_ADD || inst->op == IR_SUB) && second->kind == IR_OPD_IMM) {
		opcode = A64_ADD;
		other_opcode = A64_SUB;
		if (inst->op == IR_SUB) {
			opcode = A64_SUB;
			other_opcode = A64_ADD;
		}

		signed_value = a64_sign_extend(second->u.imm, ir_type_size(inst->type));
		negated = (uint64_t)0 - (uint64_t)signed_value;
		if (signed_value >= 0) {
			encodable = a64_add_immediate((uint64_t)signed_value, &imm12, &shift12);
			if (encodable) {
				a64_emit3(isel, opcode, cg_opd_reg(result, size), cg_opd_reg(left, size), cg_opd_imm(signed_value, size));
				return;
			}
		} else {
			encodable = a64_add_immediate(negated, &imm12, &shift12);
			if (encodable) {
				a64_emit3(isel, other_opcode, cg_opd_reg(result, size), cg_opd_reg(left, size), cg_opd_imm((int64_t)negated, size));
				return;
			}
		}
	}

	/* A bitwise operation with a constant takes a logical immediate when the pattern is one. */
	if ((inst->op == IR_AND || inst->op == IR_OR || inst->op == IR_XOR) && second->kind == IR_OPD_IMM) {
		opcode = A64_AND;
		if (inst->op == IR_OR)
			opcode = A64_ORR;
		else if (inst->op == IR_XOR)
			opcode = A64_EOR;

		/* A w register sees 32 bits and an x register 64. */
		width = 32;
		bits = second->u.imm & a64_type_mask(inst->type);
		if (size == 8)
			width = 64;

		encodable = a64_logical_immediate(bits, width, &n, &immr, &imms);
		if (encodable) {
			a64_emit3(isel, opcode, cg_opd_reg(result, size), cg_opd_reg(left, size), cg_opd_imm((int64_t)bits, size));
			return;
		}
	}

	/* Any other second operand is a register. */
	right = a64_value(isel, second, inst->type);
	opcode = A64_ADD;
	if (inst->op == IR_SUB)
		opcode = A64_SUB;
	else if (inst->op == IR_AND)
		opcode = A64_AND;
	else if (inst->op == IR_OR)
		opcode = A64_ORR;
	else if (inst->op == IR_XOR)
		opcode = A64_EOR;

	a64_emit3(isel, opcode, cg_opd_reg(result, size), cg_opd_reg(left, size), cg_opd_reg(right, size));
}

/* Lowers constant multiplication by 0, 1, -1, 2^n, 2^n + 1 (3, 5, 9, ...) or 2^n - 1 in at most two instructions. */
static int
a64_lower_mul_const(
	struct a64_isel *isel,
	cg_reg result,
	cg_reg left,
	enum ir_type type,
	unsigned size,
	uint64_t imm)
{
	uint64_t c;
	uint64_t type_mask;
	unsigned bit_width;
	unsigned shift_n;
	struct cg_inst *add_inst;
	cg_reg tmp;

	bit_width = (size == 8) ? 64U : 32U;
	type_mask = a64_type_mask(type);
	c = imm & type_mask;

	if (c == 0) {
		a64_move_constant(isel, result, 0, size);
		return 1;
	}

	if (c == 1) {
		a64_emit2(isel, A64_MOV, cg_opd_reg(result, size), cg_opd_reg(left, size));
		return 1;
	}

	if (c == type_mask) {
		a64_emit2(isel, A64_NEG, cg_opd_reg(result, size), cg_opd_reg(left, size));
		return 1;
	}

	if ((c & (c - 1U)) == 0) {
		shift_n = 0;
		while ((c >> shift_n) > 1U)
			shift_n++;
		if (shift_n < bit_width) {
			a64_emit3(isel, A64_LSL, cg_opd_reg(result, size), cg_opd_reg(left, size), cg_opd_imm((int64_t)shift_n, size));
			return 1;
		}
	}

	/* Constant 3, 5, 9 (and any 2^n + 1): add r, a, a, lsl #n (1 instruction). */
	if (c > 2 && ((c - 1U) & (c - 2U)) == 0) {
		shift_n = 0;
		while (((c - 1U) >> shift_n) > 1U)
			shift_n++;
		if (shift_n >= 1 && shift_n < bit_width) {
			add_inst = a64_append(isel, A64_ADD, 4);
			add_inst->op[0] = cg_opd_reg(result, size);
			add_inst->op[1] = cg_opd_reg(left, size);
			add_inst->op[2] = cg_opd_reg(left, size);
			add_inst->op[3] = cg_opd_imm((int64_t)shift_n, CG_MEM_EXT_NONE);
			return 1;
		}
	}

	/* Constant 2^n - 1 (3 <= n < bit_width): lsl + sub (2 instructions, never more than movz + mul). */
	if (c >= 7 && c < type_mask && ((c + 1U) & c) == 0) {
		shift_n = 0;
		while (((c + 1U) >> shift_n) > 1U)
			shift_n++;
		if (shift_n >= 3 && shift_n < bit_width) {
			tmp = a64_new_register(isel, A64_CLASS_GPR);
			a64_emit3(isel, A64_LSL, cg_opd_reg(tmp, size), cg_opd_reg(left, size), cg_opd_imm((int64_t)shift_n, size));
			a64_emit3(isel, A64_SUB, cg_opd_reg(result, size), cg_opd_reg(tmp, size), cg_opd_reg(left, size));
			return 1;
		}
	}

	return 0;
}

/* Lowers a negation or a bitwise complement. */
static void
a64_lower_unary(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	unsigned size;
	uint32_t opcode;

	result = isel->vreg_map[inst->result];
	size = a64_reg_size(inst->type);
	source = a64_value(isel, &inst->a[0], inst->type);

	/* neg is a subtraction from the zero register; mvn is an or-not with it. */
	opcode = A64_NEG;
	if (inst->op == IR_NOT)
		opcode = A64_MVN;

	a64_emit2(isel, opcode, cg_opd_reg(result, size), cg_opd_reg(source, size));
}

/*
 * Extends a narrow value into a new w register, by the sign or by zero.
 *
 * An I32 or I64 value needs no extension and is returned as it is; a constant
 * is made already extended.
 */
static cg_reg
a64_extended(
	struct a64_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type,
	int is_signed)
{
	cg_reg source;
	cg_reg extended;
	uint64_t bits;

	/* A constant is made directly in its extended form. */
	if (operand->kind == IR_OPD_IMM) {
		extended = a64_new_register(isel, A64_CLASS_GPR);
		bits = operand->u.imm & a64_type_mask(type);
		if (is_signed && (type == IR_I8 || type == IR_I16))
			bits = (uint64_t)a64_sign_extend(bits, ir_type_size(type)) & 0xffffffffU;

		a64_move_constant(isel, extended, bits, a64_reg_size(type));
		return extended;
	}

	source = a64_value(isel, operand, type);

	/* A full 32 or 64-bit value is used as it is. */
	if (type != IR_I8 && type != IR_I16)
		return source;

	/* A narrow value is extended into a new register. */
	extended = a64_new_register(isel, A64_CLASS_GPR);
	a64_extend_register(isel, extended, source, type, is_signed);

	/* Succeeded: the extended value. */
	return extended;
}

/* Extends the low byte or halfword of a register into dst, as a 32-bit value. */
void
a64_extend_register(
	struct a64_isel *isel,
	cg_reg dst,
	cg_reg src,
	enum ir_type type,
	int is_signed)
{
	uint32_t opcode;

	/* The extension instruction by width and signedness. */
	if (type == IR_I8)
		opcode = is_signed ? A64_SXTB : A64_UXTB;
	else
		opcode = is_signed ? A64_SXTH : A64_UXTH;

	a64_emit2(isel, opcode, cg_opd_reg(dst, 4), cg_opd_reg(src, 4));
}

/* Lowers a division or a remainder. */
static void
a64_lower_division(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg dividend;
	cg_reg divisor;
	cg_reg quotient;
	cg_reg product;
	unsigned size;
	int is_signed;
	int is_remainder;
	uint32_t opcode;

	result = isel->vreg_map[inst->result];
	size = a64_reg_size(inst->type);
	is_signed = (inst->op == IR_SDIV || inst->op == IR_SREM);
	is_remainder = (inst->op == IR_SREM || inst->op == IR_UREM);

	/* A narrow operand is extended to 32 bits first, so that the upper bits do not matter. */
	dividend = a64_extended(isel, &inst->a[0], inst->type, is_signed);
	divisor = a64_extended(isel, &inst->a[1], inst->type, is_signed);

	opcode = A64_UDIV;
	if (is_signed)
		opcode = A64_SDIV;

	/* A quotient is one divide. */
	if (!is_remainder) {
		a64_emit3(isel, opcode, cg_opd_reg(result, size), cg_opd_reg(dividend, size), cg_opd_reg(divisor, size));
		return;
	}

	/* A remainder is the dividend less the quotient times the divisor (msub would read three registers). */
	quotient = a64_new_register(isel, A64_CLASS_GPR);
	product = a64_new_register(isel, A64_CLASS_GPR);
	a64_emit3(isel, opcode, cg_opd_reg(quotient, size), cg_opd_reg(dividend, size), cg_opd_reg(divisor, size));
	a64_emit3(isel, A64_MUL, cg_opd_reg(product, size), cg_opd_reg(quotient, size), cg_opd_reg(divisor, size));
	a64_emit3(isel, A64_SUB, cg_opd_reg(result, size), cg_opd_reg(dividend, size), cg_opd_reg(product, size));
}

/* Lowers a shift, extending a narrow operand first when the shift brings upper bits down. */
static void
a64_lower_shift(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg value;
	cg_reg amount;
	cg_reg neg_amount;
	unsigned size;
	unsigned bits;
	uint32_t opcode;
	int64_t count;

	result = isel->vreg_map[inst->result];
	size = a64_reg_size(inst->type);
	bits = 32;
	if (size == 8)
		bits = 64;

	/* Left shifts and rotations keep the low bits whatever the upper ones are; right shifts need them defined. */
	if (inst->op == IR_SHL || inst->op == IR_ROTL)
		value = a64_value(isel, &inst->a[0], inst->type);
	else
		value = a64_extended(isel, &inst->a[0], inst->type, inst->op == IR_ASHR);

	/* Left rotation lowers to ROR by (bits - n) mod bits for constants, or NEG + RORV for registers. */
	if (inst->op == IR_ROTL) {
		if (inst->a[1].kind == IR_OPD_IMM) {
			count = (int64_t)((bits - (unsigned)(inst->a[1].u.imm & (uint64_t)(bits - 1))) & (bits - 1));
			a64_emit3(isel, A64_ROR, cg_opd_reg(result, size), cg_opd_reg(value, size), cg_opd_imm(count, size));
			return;
		}

		amount = a64_value(isel, &inst->a[1], inst->type);
		neg_amount = a64_new_register(isel, A64_CLASS_GPR);
		a64_emit2(isel, A64_NEG, cg_opd_reg(neg_amount, size), cg_opd_reg(amount, size));
		a64_emit3(isel, A64_ROR, cg_opd_reg(result, size), cg_opd_reg(value, size), cg_opd_reg(neg_amount, size));
		return;
	}

	opcode = A64_LSL;
	if (inst->op == IR_LSHR)
		opcode = A64_LSR;
	else if (inst->op == IR_ASHR)
		opcode = A64_ASR;

	/* A constant amount is part of the instruction. */
	if (inst->a[1].kind == IR_OPD_IMM) {
		count = (int64_t)(inst->a[1].u.imm & (uint64_t)(bits - 1));
		a64_emit3(isel, opcode, cg_opd_reg(result, size), cg_opd_reg(value, size), cg_opd_imm(count, size));
		return;
	}

	/* Any other amount is a register; the machine takes it modulo the width. */
	amount = a64_value(isel, &inst->a[1], inst->type);
	a64_emit3(isel, opcode, cg_opd_reg(result, size), cg_opd_reg(value, size), cg_opd_reg(amount, size));
}

/* Compares a register with a constant, as an immediate when it fits and from a register otherwise. */
static void
a64_emit_compare_constant(
	struct a64_isel *isel,
	cg_reg reg,
	int64_t value,
	unsigned size)
{
	cg_reg constant;
	uint64_t negated;
	uint64_t mask;
	unsigned imm12;
	unsigned shift12;
	int encodable;

	/* A nonnegative constant that an add holds is an immediate of cmp. */
	if (value >= 0) {
		encodable = a64_add_immediate((uint64_t)value, &imm12, &shift12);
		if (encodable) {
			a64_emit2(isel, A64_CMP, cg_opd_reg(reg, size), cg_opd_imm(value, size));
			return;
		}
	}

	/* A negative constant whose magnitude an add holds is an immediate of cmn; the instruction carries the negative value. */
	if (value < 0) {
		negated = (uint64_t)0 - (uint64_t)value;
		encodable = a64_add_immediate(negated, &imm12, &shift12);
		if (encodable) {
			a64_emit2(isel, A64_CMP, cg_opd_reg(reg, size), cg_opd_imm(value, size));
			return;
		}
	}

	/* Any other constant is made in a register. */
	mask = ~(uint64_t)0;
	if (size == 4)
		mask = 0xffffffffU;

	constant = a64_new_register(isel, A64_CLASS_GPR);
	a64_move_constant(isel, constant, (uint64_t)value & mask, size);
	a64_emit2(isel, A64_CMP, cg_opd_reg(reg, size), cg_opd_reg(constant, size));
}

/* Extends the two operands of a comparison of a narrow type to 32 bits by the signedness of the comparison. */
static void
a64_extend_for_compare(
	struct a64_isel *isel,
	cg_reg *left,
	cg_reg *right,
	enum ir_type type,
	int is_signed)
{
	cg_reg extended;

	/* Only 8 and 16-bit values have upper bits that are not defined. */
	if (type != IR_I8 && type != IR_I16)
		return;

	/* The left operand. */
	extended = a64_new_register(isel, A64_CLASS_GPR);
	a64_extend_register(isel, extended, *left, type, is_signed);
	*left = extended;

	/* The right operand, when it is a register. */
	if (right != NULL) {
		extended = a64_new_register(isel, A64_CLASS_GPR);
		a64_extend_register(isel, extended, *right, type, is_signed);
		*right = extended;
	}
}

/*
 * Tells whether an IR_AND, the following IR_ICMP against zero, and the
 * following IR_CBR fuse into a single TBZ or TBNZ instruction.
 *
 * Values referenced: [ARMARM] "TBZ" and "TBNZ" (single-bit test and branch).
 */
static int
a64_test_branch_and_fused(
	const struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next,
	const struct ir_inst *third,
	const struct ir_operand **val_op_out,
	unsigned *bit_out,
	uint32_t *opcode_out)
{
	const struct ir_operand *val_op;
	uint64_t mask;
	uint64_t bits;
	unsigned bit;
	int has_zero;

	if ((isel->func->passes & IR_PASS_TEST_BRANCH) == 0)
		return 0;

	if (inst->op != IR_AND || (inst->type != IR_I32 && inst->type != IR_I64) || inst->result == 0)
		return 0;

	if (isel->def_count[inst->result] != 1 || isel->use_count[inst->result] != 1)
		return 0;

	if (next == NULL || next->op != IR_ICMP || next->type != inst->type)
		return 0;

	if (next->cond != IR_EQ && next->cond != IR_NE)
		return 0;

	if (!a64_branch_fused(isel, next, third))
		return 0;

	/* Finds the power-of-two mask operand in the AND. */
	mask = a64_type_mask(inst->type);
	bits = 0;
	val_op = NULL;
	if (inst->a[1].kind == IR_OPD_IMM) {
		bits = inst->a[1].u.imm & mask;
		val_op = &inst->a[0];
	} else if (inst->a[0].kind == IR_OPD_IMM) {
		bits = inst->a[0].u.imm & mask;
		val_op = &inst->a[1];
	}

	if (bits == 0 || (bits & (bits - 1)) != 0 || val_op == NULL)
		return 0;

	/* Verifies the comparison tests the AND result against zero. */
	has_zero = 0;
	if (next->a[0].kind == IR_OPD_VREG && next->a[0].u.vreg == inst->result &&
	    next->a[1].kind == IR_OPD_IMM && (next->a[1].u.imm & mask) == 0)
		has_zero = 1;
	else if (next->a[1].kind == IR_OPD_VREG && next->a[1].u.vreg == inst->result &&
		 next->a[0].kind == IR_OPD_IMM && (next->a[0].u.imm & mask) == 0)
		has_zero = 1;

	if (!has_zero)
		return 0;

	bit = 0;
	while ((bits >> bit) > 1)
		bit++;

	*val_op_out = val_op;
	*bit_out = bit;
	*opcode_out = (next->cond == IR_EQ) ? A64_TBZ : A64_TBNZ;
	return 1;
}

/* Lowers a fused (x & 2^k) == 0 / != 0 branch using TBZ or TBNZ. */
static void
a64_lower_test_branch_and(
	struct a64_isel *isel,
	const struct ir_operand *val_op,
	enum ir_type type,
	unsigned bit,
	uint32_t opcode,
	const struct ir_inst *branch)
{
	cg_reg reg;
	unsigned reg_size;

	reg = a64_value(isel, val_op, type);
	reg_size = (bit >= 32) ? 8U : 4U;
	a64_emit3(isel, opcode, cg_opd_reg(reg, reg_size), cg_opd_imm((int64_t)bit, 4), cg_opd_block(a64_ir_block(isel, branch->a[1].u.block)));
	a64_emit1(isel, A64_B, cg_opd_block(a64_ir_block(isel, branch->a[2].u.block)));
}

/*
 * Tries lowering a fused comparison against zero directly to CBZ/CBNZ or sign-bit TBZ/TBNZ.
 *
 * Values referenced: [ARMARM] "CBZ", "CBNZ", "TBZ" and "TBNZ".
 */
static int
a64_lower_test_branch_icmp(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	const struct ir_operand *val_op;
	enum ir_cond cond;
	uint64_t mask;
	cg_reg reg;
	uint32_t opcode;
	unsigned reg_size;
	unsigned bit;

	if (branch == NULL || (isel->func->passes & IR_PASS_TEST_BRANCH) == 0)
		return 0;

	mask = a64_type_mask(inst->type);
	val_op = NULL;
	cond = inst->cond;
	if (inst->a[1].kind == IR_OPD_IMM && (inst->a[1].u.imm & mask) == 0) {
		val_op = &inst->a[0];
	} else if (inst->a[0].kind == IR_OPD_IMM && (inst->a[0].u.imm & mask) == 0 && inst->a[1].kind == IR_OPD_VREG) {
		val_op = &inst->a[1];
		if (cond == IR_SLT)
			cond = IR_SGT;
		else if (cond == IR_SGE)
			cond = IR_SLE;
		else if (cond == IR_SGT)
			cond = IR_SLT;
		else if (cond == IR_SLE)
			cond = IR_SGE;
	}

	if (val_op == NULL)
		return 0;

	/* x == 0 / x != 0 uses CBZ/CBNZ for I32/I64, and for I8/I16 only when upper bits are known zero. */
	if (cond == IR_EQ || cond == IR_NE) {
		if (inst->type == IR_I32 || inst->type == IR_I64) {
			reg_size = a64_reg_size(inst->type);
		} else if (isel->vreg_widths != NULL &&
			   val_op->kind == IR_OPD_VREG &&
			   isel->vreg_widths[val_op->u.vreg] <= ir_type_size(inst->type) * 8U) {
			reg_size = 4U;
		} else {
			return 0;
		}

		reg = a64_value(isel, val_op, inst->type);
		opcode = (cond == IR_EQ) ? A64_CBZ : A64_CBNZ;
		a64_emit2(isel, opcode, cg_opd_reg(reg, reg_size), cg_opd_block(a64_ir_block(isel, branch->a[1].u.block)));
		a64_emit1(isel, A64_B, cg_opd_block(a64_ir_block(isel, branch->a[2].u.block)));
		return 1;
	}

	/* Signed x < 0 / x >= 0 on I32/I64 tests the sign bit directly with TBNZ/TBZ. */
	if ((cond == IR_SLT || cond == IR_SGE) && (inst->type == IR_I32 || inst->type == IR_I64)) {
		bit = (inst->type == IR_I64) ? 63U : 31U;
		reg_size = (inst->type == IR_I64) ? 8U : 4U;
		reg = a64_value(isel, val_op, inst->type);
		opcode = (cond == IR_SLT) ? A64_TBNZ : A64_TBZ;
		a64_emit3(isel, opcode, cg_opd_reg(reg, reg_size), cg_opd_imm((int64_t)bit, 4), cg_opd_block(a64_ir_block(isel, branch->a[1].u.block)));
		a64_emit1(isel, A64_B, cg_opd_block(a64_ir_block(isel, branch->a[2].u.block)));
		return 1;
	}

	return 0;
}

/* Lowers an integer comparison, fused with its branch when it is next. */
static void
a64_lower_icmp(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	cg_reg result;
	cg_reg left;
	cg_reg right;
	unsigned size;
	unsigned cond;
	int is_signed;
	int64_t value;

	if (a64_lower_test_branch_icmp(isel, inst, branch))
		return;

	size = a64_reg_size(inst->type);
	cond = a64_icmp_condition[inst->cond - IR_EQ];

	/* An ordered comparison by the signed conditions extends by the sign; the others by zero. */
	is_signed = (inst->cond == IR_SLT || inst->cond == IR_SLE || inst->cond == IR_SGT || inst->cond == IR_SGE);

	/* The left operand is a register. */
	left = a64_value(isel, &inst->a[0], inst->type);

	/* A constant right operand is compared as the value it is in the operand's width, extended the way the comparison extends. */
	if (inst->a[1].kind == IR_OPD_IMM) {
		a64_extend_for_compare(isel, &left, NULL, inst->type, is_signed);
		if (inst->type == IR_I8 || inst->type == IR_I16) {
			if (is_signed)
				value = a64_sign_extend(inst->a[1].u.imm, ir_type_size(inst->type));
			else
				value = (int64_t)(inst->a[1].u.imm & a64_type_mask(inst->type));
		} else {
			value = a64_sign_extend(inst->a[1].u.imm, ir_type_size(inst->type));
		}

		a64_emit_compare_constant(isel, left, value, size);
	} else {
		right = a64_value(isel, &inst->a[1], inst->type);
		a64_extend_for_compare(isel, &left, &right, inst->type, is_signed);
		a64_emit2(isel, A64_CMP, cg_opd_reg(left, size), cg_opd_reg(right, size));
	}

	/* The value of the comparison, or the branch that tests it. */
	if (branch == NULL) {
		result = isel->vreg_map[inst->result];
		a64_emit2(isel, A64_CSET, cg_opd_reg(result, 4), cg_opd_imm((int64_t)cond, 4));
		return;
	}

	a64_emit2(isel, A64_BCOND, cg_opd_imm((int64_t)cond, 4), cg_opd_block(a64_ir_block(isel, branch->a[1].u.block)));
	a64_emit1(isel, A64_B, cg_opd_block(a64_ir_block(isel, branch->a[2].u.block)));
}

/* Lowers sign extension, zero extension and truncation. */
static void
a64_lower_int_conversion(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg source;
	unsigned size;
	unsigned move_size;
	unsigned from_bits;
	unsigned src_width;
	uint64_t bits;
	uint32_t opcode;

	result = isel->vreg_map[inst->result];
	size = a64_reg_size(inst->type);

	/* A constant is converted at compile time. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		bits = inst->a[0].u.imm & a64_type_mask(inst->from_type);
		if (inst->op == IR_SEXT)
			bits = (uint64_t)a64_sign_extend(bits, ir_type_size(inst->from_type));

		a64_move_constant(isel, result, bits & a64_type_mask(inst->type), size);
		return;
	}

	source = a64_value(isel, &inst->a[0], inst->from_type);

	/* A truncation is a copy of the low bits; with wide-copy the move spans all 64 bits so allocation may drop it. */
	if (inst->op == IR_TRUNC) {
		move_size = 4;
		if ((isel->func->passes & IR_PASS_WIDE_COPY) != 0)
			move_size = 8;

		a64_emit2(isel, A64_MOV, cg_opd_reg(result, move_size), cg_opd_reg(source, move_size));
		return;
	}

	/* Drops extensions whose input already has all upper bits zero. */
	if ((isel->func->passes & IR_PASS_DROP_EXTEND) != 0 &&
	    isel->vreg_widths != NULL &&
	    inst->a[0].kind == IR_OPD_VREG &&
	    (inst->op == IR_ZEXT || inst->op == IR_SEXT)) {
		from_bits = ir_type_size(inst->from_type) * 8;
		src_width = isel->vreg_widths[inst->a[0].u.vreg];
		if ((inst->op == IR_ZEXT && src_width <= from_bits) ||
		    (inst->op == IR_SEXT && src_width <= from_bits - 1)) {
			a64_emit2(isel, A64_MOV, cg_opd_reg(result, 8), cg_opd_reg(source, 8));
			return;
		}
	}

	/* An extension is the instruction for the width of the source. */
	if (inst->op == IR_SEXT) {
		if (inst->from_type == IR_I8)
			opcode = A64_SXTB;
		else if (inst->from_type == IR_I16)
			opcode = A64_SXTH;
		else
			opcode = A64_SXTW;
	} else {
		if (inst->from_type == IR_I8)
			opcode = A64_UXTB;
		else if (inst->from_type == IR_I16)
			opcode = A64_UXTH;
		else
			opcode = A64_UXTW;
	}

	a64_emit2(isel, opcode, cg_opd_reg(result, size), cg_opd_reg(source, 4));
}

/*
 * Returns the MIR memory operand for a LOAD or STORE at inst_id, using its
 * folded base + index * scale + extend form when present.
 */
struct cg_operand
a64_load_store_address(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	uint32_t inst_id,
	unsigned size)
{
	const struct cg_mem_form *form;
	struct cg_operand memory;

	if (isel->mem_form != NULL && isel->mem_form[inst_id].scale != 0) {
		form = &isel->mem_form[inst_id];
		memory = cg_opd_mem(isel->vreg_map[form->base],
				    isel->vreg_map[form->index],
				    form->scale,
				    form->disp,
				    size);
		memory.u.mem.extend = form->extend;
		return memory;
	}

	return a64_address(isel, &inst->a[0], inst->offset, size);
}

/* Lowers a load of each size. */
static void
a64_lower_load(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	struct cg_operand memory;
	unsigned access;

	result = isel->vreg_map[inst->result];
	access = ir_type_size(inst->type);

	/* The loaded byte, halfword or word fills the low bits of the register and clears the rest. */
	memory = a64_load_store_address(isel, inst, isel->current_inst_id, access);
	a64_emit2(isel, A64_LDR, cg_opd_reg(result, a64_reg_size(inst->type)), memory);
}

/* Tells whether an IR_LOAD and the following ZEXT or SEXT combine into one extending load. */
static int
a64_load_extend_fused(
	const struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	if ((isel->func->passes & IR_PASS_DROP_EXTEND) == 0)
		return 0;

	if (next == NULL || inst->op != IR_LOAD || ir_type_is_float(inst->type) || inst->result == 0)
		return 0;

	if (isel->folded_inst != NULL && isel->folded_inst[isel->current_inst_id + 1] != 0)
		return 0;

	if (next->op != IR_ZEXT && next->op != IR_SEXT)
		return 0;

	if (next->a[0].kind != IR_OPD_VREG || next->a[0].u.vreg != inst->result)
		return 0;

	if (isel->def_count[inst->result] != 1 || isel->use_count[inst->result] != 1)
		return 0;

	/* Succeeded: the load and extension lower as one instruction. */
	return 1;
}

/* Lowers a fused IR_LOAD followed immediately by IR_ZEXT or IR_SEXT into one instruction. */
static void
a64_lower_load_extend(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	cg_reg result;
	struct cg_operand memory;
	unsigned access;
	unsigned reg_size;

	result = isel->vreg_map[next->result];
	access = ir_type_size(inst->type);
	memory = a64_load_store_address(isel, inst, isel->current_inst_id, access);

	/* Zero-extending loads always target a w register, clearing bits 32..63 as well. */
	if (next->op == IR_ZEXT) {
		a64_emit2(isel, A64_LDR, cg_opd_reg(result, 4), memory);
		return;
	}

	/* Sign-extending loads carry a third immediate operand so emission picks ldrsb/ldrsh/ldrsw. */
	reg_size = a64_reg_size(next->type);
	a64_emit3(isel, A64_LDR, cg_opd_reg(result, reg_size), memory, cg_opd_imm(1, 4));
}

/* Lowers a store of each size. */
static void
a64_lower_store(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	uint64_t mask;
	cg_reg value;
	struct cg_operand memory;
	unsigned access;
	unsigned size;

	access = ir_type_size(inst->type);
	size = a64_reg_size(inst->type);
	memory = a64_load_store_address(isel, inst, isel->current_inst_id, access);

	/* A zero is stored from the zero register. */
	mask = a64_type_mask(inst->type);
	if (inst->a[1].kind == IR_OPD_IMM && (inst->a[1].u.imm & mask) == 0) {
		a64_emit2(isel, A64_STR, cg_opd_reg(A64_XZR, size), memory);
		return;
	}

	/* Any other value is a register. */
	value = a64_value(isel, &inst->a[1], inst->type);
	a64_emit2(isel, A64_STR, cg_opd_reg(value, size), memory);
}

/* Returns the register a clobber names (the canonical x<N> or v<N> the IR keeps), or CG_REG_NONE. */
static cg_reg
a64_asm_clobber_register(
	const char *name)
{
	unsigned long number;
	size_t position;
	cg_reg first;
	unsigned limit;

	/* The two families of names. */
	if (name[0] == 'x') {
		first = A64_X0;
		limit = 31;
	} else if (name[0] == 'v') {
		first = A64_V0;
		limit = 32;
	} else {
		return CG_REG_NONE;
	}

	/* A decimal number without a sign or leading zeros follows. */
	if (name[1] < '0' || name[1] > '9')
		return CG_REG_NONE;

	if (name[1] == '0' && name[2] != '\0')
		return CG_REG_NONE;

	number = 0;
	for (position = 1;
	     name[position] != '\0';
	     position++) {
		if (name[position] < '0' || name[position] > '9' || position > 2)
			return CG_REG_NONE;

		number = number * 10 + (unsigned long)(name[position] - '0');
	}

	if (number >= limit)
		return CG_REG_NONE;

	/* Succeeded: the register of that number. */
	return first + (cg_reg)number;
}

/* Returns the first register of an allocation table that is not taken, or CG_REG_NONE. */
static cg_reg
a64_asm_first_free(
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
a64_asm_list_has(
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
a64_asm_add(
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
a64_asm_choose_registers(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	cg_reg *place)
{
	const struct ir_asm *description;
	const struct ir_asm_operand *operand;
	const cg_reg *table;
	unsigned char taken[A64_REG_LIMIT];
	cg_reg reg;
	unsigned number;

	description = inst->inline_asm;
	memset(taken, 0, sizeof(taken));

	/* The registers the statement destroys. */
	for (number = 0;
	     number < description->clobber_count;
	     number++) {
		reg = a64_asm_clobber_register(description->clobbers[number]);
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

		reg = a64_asm_clobber_register(operand->reg);
		if (reg == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "asm operand in a register that names no register");

		/* The spill reloads of the other inputs would overwrite it. */
		if (a64_asm_list_has(a64_gpr_scratch, reg) || a64_asm_list_has(a64_fpr_scratch, reg)) {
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
		if (operand->letter != 'r' && operand->letter != 'w')
			continue;

		if (place[number] != CG_REG_NONE)
			continue;

		table = a64_gpr_allocatable;
		if (operand->letter == 'w')
			table = a64_fpr_allocatable;

		reg = a64_asm_first_free(table, taken);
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

		if (operand->letter != 'r' && operand->letter != 'w' && operand->letter != 'm')
			continue;

		table = a64_gpr_allocatable;
		if (operand->letter == 'w')
			table = a64_fpr_allocatable;

		reg = a64_asm_first_free(table, taken);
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
 * registers, one A64_ASM instruction stands for the text, and the outputs are
 * stored from their registers.  Like a call, the values are all evaluated
 * before any fixed register is written.  An input of 32 bits or fewer is
 * moved with a w move, so its upper 32 bits are zero; the bits above its own
 * width are not defined for an 8-bit or 16-bit input.
 */
static void
a64_lower_asm(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_asm *description;
	const struct ir_asm_operand *operand;
	struct cg_asm *result;
	struct cg_asm_operand *placed;
	struct cg_inst *machine;
	struct cg_operand memory;
	cg_reg values[IR_ASM_MAX_OPERANDS];
	cg_reg place[IR_ASM_MAX_OPERANDS];
	unsigned char destroyed[A64_REG_LIMIT];
	cg_reg reg;
	unsigned size;
	unsigned number;
	unsigned reg_class;
	int status;

	description = inst->inline_asm;

	/* Decides every register first, so that nothing is written when none is left. */
	status = a64_asm_choose_registers(isel, inst, place);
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
			values[number] = a64_value(isel, &operand->value, IR_I64);
			continue;
		}

		if (number < description->output_count)
			continue;

		if (operand->value.kind == IR_OPD_IMM)
			continue;

		values[number] = a64_value(isel, &operand->value, operand->type);
	}

	/* Puts the inputs in their registers, then the addresses of the memory outputs. */
	for (number = description->output_count;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->letter == 'i' || operand->letter == 'n')
			continue;

		if (operand->letter == 'm') {
			a64_emit2(isel, A64_MOV, cg_opd_reg(place[number], 8), cg_opd_reg(values[number], 8));
			continue;
		}

		size = ir_type_size(operand->type);
		if (operand->value.kind == IR_OPD_IMM)
			a64_move_constant(isel, place[number], (uint64_t)a64_sign_extend(operand->value.u.imm, size), a64_reg_size(operand->type));
		else if (operand->type == IR_F32 || operand->type == IR_F64)
			a64_emit2(isel, A64_FMOV, cg_opd_reg(place[number], size), cg_opd_reg(values[number], size));
		else
			a64_emit2(isel, A64_MOV, cg_opd_reg(place[number], a64_reg_size(operand->type)), cg_opd_reg(values[number], a64_reg_size(operand->type)));
	}

	for (number = 0;
	     number < description->output_count;
	     number++) {
		if (description->operands[number].letter == 'm')
			a64_emit2(isel, A64_MOV, cg_opd_reg(place[number], 8), cg_opd_reg(values[number], 8));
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
			placed[number].imm = a64_sign_extend(operand->value.u.imm, size);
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
			a64_asm_add(result->uses, placed[number].reg);
		else if (placed[number].kind == CG_ASM_REG && number >= description->output_count)
			a64_asm_add(result->uses, placed[number].reg);
	}

	/* What it writes: the registers of the outputs. */
	for (number = 0;
	     number < description->output_count;
	     number++) {
		if (placed[number].kind == CG_ASM_REG)
			a64_asm_add(result->defs, placed[number].reg);
	}

	/* What it destroys, by register number. */
	memset(destroyed, 0, sizeof(destroyed));
	for (number = 0;
	     number < description->clobber_count;
	     number++)
		destroyed[a64_asm_clobber_register(description->clobbers[number])] = 1;

	for (reg = A64_X0;
	     reg <= A64_V31;
	     reg++) {
		if (destroyed[reg] != 0)
			a64_asm_add(result->clobbers, reg);
	}

	machine = a64_append(isel, A64_ASM, 0);
	machine->inline_asm = result;

	/* The outputs are stored from their registers. */
	for (number = 0;
	     number < description->output_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->letter == 'm')
			continue;

		size = ir_type_size(operand->type);
		memory = a64_address(isel, &operand->value, 0, size);
		if (operand->type == IR_F32 || operand->type == IR_F64)
			a64_emit2(isel, A64_STR_FP, cg_opd_reg(place[number], size), memory);
		else
			a64_emit2(isel, A64_STR, cg_opd_reg(place[number], a64_reg_size(operand->type)), memory);
	}

	/* Allocation does not count a fixed register as used, so the callee-saved registers the statement writes or destroys are recorded here for the prologue. */
	for (reg = A64_X0;
	     reg <= A64_V31;
	     reg++) {
		reg_class = A64_CLASS_GPR;
		if (reg >= A64_V0)
			reg_class = A64_CLASS_FPR;

		if (((a64_classes[reg_class].callee_saved >> reg) & 1U) == 0)
			continue;

		if (!a64_asm_list_has(result->uses, reg) && !a64_asm_list_has(result->defs, reg) && !a64_asm_list_has(result->clobbers, reg))
			continue;

		isel->out->used_callee_saved |= (uint64_t)1 << reg;
	}
}

/* Copies size bytes between two memory operands, inline through one register or by the library for a large block. */
void
a64_copy_memory(
	struct a64_isel *isel,
	const struct cg_operand *dst,
	const struct cg_operand *src,
	uint64_t size)
{
	cg_reg temporary;
	cg_reg dst_reg;
	cg_reg src_reg;
	struct cg_operand arguments[3];
	struct cg_operand load_memory;
	struct cg_operand store_memory;
	uint64_t offset;
	unsigned piece;
	unsigned reg_size;

	/* A large block is copied by the library. */
	if (size > A64_INLINE_BLOCK_LIMIT) {
		dst_reg = a64_memory_address(isel, dst);
		src_reg = a64_memory_address(isel, src);
		arguments[0] = cg_opd_reg(dst_reg, 8);
		arguments[1] = cg_opd_reg(src_reg, 8);
		arguments[2] = cg_opd_imm((int64_t)size, 8);
		a64_call_runtime(isel, "memcpy", arguments, 3);
		return;
	}

	/* Moves the block through one general register, a piece at a time from the low end. */
	temporary = a64_new_register(isel, A64_CLASS_GPR);
	offset = 0;
	while (offset < size) {
		piece = 1;
		if (size - offset >= 8)
			piece = 8;
		else if (size - offset >= 4)
			piece = 4;
		else if (size - offset >= 2)
			piece = 2;

		reg_size = 4;
		if (piece == 8)
			reg_size = 8;

		load_memory = a64_memory_at(isel, src, (int64_t)offset, piece);
		a64_emit2(isel, A64_LDR, cg_opd_reg(temporary, reg_size), load_memory);
		store_memory = a64_memory_at(isel, dst, (int64_t)offset, piece);
		a64_emit2(isel, A64_STR, cg_opd_reg(temporary, reg_size), store_memory);
		offset += piece;
	}
}

/* Fills size bytes inline with the bytes of a register, a piece of 8, 4, 2 or 1 bytes at a time. */
static void
a64_fill_memory(
	struct a64_isel *isel,
	const struct cg_operand *dst,
	cg_reg pattern,
	uint64_t size)
{
	struct cg_operand store_memory;
	uint64_t offset;
	unsigned piece;
	unsigned reg_size;

	/* Writes the low bytes of the pattern register; every byte of it is the same. */
	offset = 0;
	while (offset < size) {
		piece = 1;
		if (size - offset >= 8)
			piece = 8;
		else if (size - offset >= 4)
			piece = 4;
		else if (size - offset >= 2)
			piece = 2;

		reg_size = 4;
		if (piece == 8)
			reg_size = 8;

		store_memory = a64_memory_at(isel, dst, (int64_t)offset, piece);
		a64_emit2(isel, A64_STR, cg_opd_reg(pattern, reg_size), store_memory);
		offset += piece;
	}
}

/* Calls a function of the C library with up to eight register or constant arguments and ignores its result. */
static void
a64_call_runtime(
	struct a64_isel *isel,
	const char *name,
	const struct cg_operand *arguments,
	unsigned count)
{
	uint32_t symbol;
	unsigned number;
	unsigned mask;

	symbol = ir_module_runtime_symbol(isel->module, name);

	/* Puts each argument in its register. */
	mask = 0;
	for (number = 0;
	     number < count;
	     number++) {
		if (arguments[number].kind == CG_OPD_REG)
			a64_emit2(isel, A64_MOV, cg_opd_reg(a64_gpr_argument_registers[number], arguments[number].size), arguments[number]);
		else
			a64_move_constant(isel, a64_gpr_argument_registers[number], (uint64_t)arguments[number].u.imm, 8);

		mask |= 1U << number;
	}

	/* Calls it. */
	a64_emit_call(isel, cg_opd_sym(symbol + 1, 0, CG_REF_CALL), mask, 0, 0, 0);
}

/* Packs the registers a call reads and the stack it uses into the immediate of the call instruction. */
static int64_t
a64_pack_call(
	unsigned gpr_mask,
	unsigned fpr_mask,
	unsigned uses_x8,
	uint64_t stack_bytes)
{
	uint64_t packed;

	/* x registers in bits 0 to 7, V registers in 8 to 15, the result address in 16 and the stack size from 20. */
	packed = (uint64_t)gpr_mask | ((uint64_t)fpr_mask << 8) | ((uint64_t)uses_x8 << 16) | (stack_bytes << 20);

	/* Succeeded: the immediate. */
	return (int64_t)packed;
}

/* Appends the call instruction and notes that the function calls. */
void
a64_emit_call(
	struct a64_isel *isel,
	struct cg_operand callee,
	unsigned gpr_mask,
	unsigned fpr_mask,
	unsigned uses_x8,
	uint64_t stack_bytes)
{
	/* The outgoing argument area must hold the largest stack of any call. */
	if (stack_bytes > isel->max_call_stack)
		isel->max_call_stack = stack_bytes;

	isel->out->has_calls = 1;
	a64_emit2(isel, A64_BL, callee, cg_opd_imm(a64_pack_call(gpr_mask, fpr_mask, uses_x8, stack_bytes), 8));
}

/* Lowers a block copy inline or as a call to memcpy. */
static void
a64_lower_memcpy(
	struct a64_isel *isel,
	const struct ir_operand *dst,
	const struct ir_operand *src,
	uint64_t size,
	unsigned align)
{
	struct cg_operand destination;
	struct cg_operand source;

	ZC_UNUSED_PARAMETER(align);

	/* Both sides are memory; the copy moves bytes whatever the alignment, which the machine allows. */
	destination = a64_address(isel, dst, 0, 8);
	source = a64_address(isel, src, 0, 8);
	a64_copy_memory(isel, &destination, &source, size);
}

/* Lowers a block fill inline or as a call to memset. */
static void
a64_lower_memset(
	struct a64_isel *isel,
	const struct ir_operand *dst,
	const struct ir_operand *byte,
	uint64_t size,
	unsigned align)
{
	struct cg_operand destination;
	struct cg_operand arguments[3];
	cg_reg pattern;
	cg_reg byte_reg;
	cg_reg repeater;
	cg_reg address;
	uint64_t pattern_bits;

	ZC_UNUSED_PARAMETER(align);

	destination = a64_address(isel, dst, 0, 8);

	/* A large block is filled by the library. */
	if (size > A64_INLINE_BLOCK_LIMIT) {
		address = a64_memory_address(isel, &destination);
		arguments[0] = cg_opd_reg(address, 8);
		if (byte->kind == IR_OPD_IMM) {
			arguments[1] = cg_opd_imm((int64_t)(byte->u.imm & 0xffU), 4);
		} else {
			byte_reg = a64_value(isel, byte, IR_I32);
			arguments[1] = cg_opd_reg(byte_reg, 4);
		}

		arguments[2] = cg_opd_imm((int64_t)size, 8);
		a64_call_runtime(isel, "memset", arguments, 3);
		return;
	}

	/* A constant byte is repeated into a pattern at compile time, and zero comes from the zero register. */
	if (byte->kind == IR_OPD_IMM) {
		pattern_bits = (byte->u.imm & 0xffU) * A64_BYTE_REPEAT;
		if (pattern_bits == 0) {
			a64_fill_memory(isel, &destination, A64_XZR, size);
			return;
		}

		pattern = a64_new_register(isel, A64_CLASS_GPR);
		a64_move_constant(isel, pattern, pattern_bits, 8);
		a64_fill_memory(isel, &destination, pattern, size);
		return;
	}

	/* Any other byte is repeated by a multiplication with 0x0101010101010101. */
	byte_reg = a64_value(isel, byte, IR_I32);
	pattern = a64_new_register(isel, A64_CLASS_GPR);
	repeater = a64_new_register(isel, A64_CLASS_GPR);
	a64_emit2(isel, A64_UXTB, cg_opd_reg(pattern, 4), cg_opd_reg(byte_reg, 4));
	a64_move_constant(isel, repeater, A64_BYTE_REPEAT, 8);
	a64_emit3(isel, A64_MUL, cg_opd_reg(pattern, 8), cg_opd_reg(pattern, 8), cg_opd_reg(repeater, 8));
	a64_fill_memory(isel, &destination, pattern, size);
}

/* Lowers a stack allocation: the size rounded up to 16 is taken from sp, and the block starts above the outgoing arguments. */
static void
a64_lower_alloca(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	cg_reg total;
	cg_reg size_reg;
	uint64_t extra;
	uint64_t bytes;
	unsigned align;

	result = isel->vreg_map[inst->result];
	total = a64_new_register(isel, A64_CLASS_GPR);
	align = inst->align;
	if (align == 0)
		align = 1;

	/* A block aligned more than the stack is over-allocated and its address rounded up. */
	extra = 0;
	if (align > 16)
		extra = align;

	/* A constant size is rounded up at compile time. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		bytes = cg_align_up(inst->a[0].u.imm + extra, 16);
		a64_move_constant(isel, total, bytes, 8);
	} else {
		/* Any other size is rounded up to a multiple of 16 by adding 15 and clearing the low four bits. */
		size_reg = a64_value(isel, &inst->a[0], IR_I64);
		a64_add_constant(isel, total, size_reg, (int64_t)(15 + extra));
		a64_emit3(isel, A64_AND, cg_opd_reg(total, 8), cg_opd_reg(total, 8), cg_opd_imm(-16, 8));
	}

	/* Takes the space and takes the address of the block. */
	a64_emit1(isel, A64_SUB_SP, cg_opd_reg(total, 8));
	a64_emit1(isel, A64_ALLOCA_ADDR, cg_opd_reg(result, 8));

	if (align > 16) {
		a64_add_constant(isel, result, result, (int64_t)(align - 1));
		a64_emit3(isel, A64_AND, cg_opd_reg(result, 8), cg_opd_reg(result, 8), cg_opd_imm(-(int64_t)align, 8));
	}

	/* The frame is addressed from x29 because sp moves. */
	isel->out->needs_frame_pointer = 1;
}

/* Lowers an unconditional or conditional branch. */
static void
a64_lower_branch(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg condition;
	uint32_t target;

	/* A jump goes to its block. */
	if (inst->op == IR_BR) {
		a64_emit1(isel, A64_B, cg_opd_block(a64_ir_block(isel, inst->a[0].u.block)));
		return;
	}

	/* A branch on a constant goes to the one block it picks. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		target = inst->a[2].u.block;
		if ((inst->a[0].u.imm & 0xffffffffU) != 0)
			target = inst->a[1].u.block;

		a64_emit1(isel, A64_B, cg_opd_block(a64_ir_block(isel, target)));
		return;
	}

	/* A condition in a register branches when it is not zero. */
	condition = a64_value(isel, &inst->a[0], IR_I32);
	a64_emit2(isel, A64_CBNZ, cg_opd_reg(condition, 4), cg_opd_block(a64_ir_block(isel, inst->a[1].u.block)));
	a64_emit1(isel, A64_B, cg_opd_block(a64_ir_block(isel, inst->a[2].u.block)));
}

/* Lowers a switch as a jump table or a chain of compares. */
static void
a64_lower_switch(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_switch *table;
	cg_reg value;
	uint64_t wanted;
	uint64_t mask;
	uint64_t span;
	uint32_t target;
	unsigned number;

	table = inst->switch_table;
	mask = a64_type_mask(inst->type);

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

		a64_emit1(isel, A64_B, cg_opd_block(a64_ir_block(isel, target)));
		return;
	}

	value = a64_value(isel, &inst->a[0], inst->type);

	/* Many cases that are close together are a table indexed by the value. */
	if (table->case_count >= A64_JUMP_TABLE_MINIMUM) {
		span = table->cases[table->case_count - 1].value - table->cases[0].value;
		if (span < A64_JUMP_TABLE_LIMIT && span + 1 <= 3 * (uint64_t)table->case_count) {
			a64_lower_switch_table(isel, inst, value);
			return;
		}
	}

	a64_lower_switch_chain(isel, inst, value);
}

/* Lowers a switch as a jump table: the value is made an index, a range check sends the rest to the default. */
static void
a64_lower_switch_table(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	cg_reg value)
{
	const struct ir_switch *table;
	cg_reg index;
	cg_reg limit;
	cg_reg minimum;
	uint32_t table_block;
	uint64_t first;
	uint64_t span;
	uint64_t wanted;
	uint64_t entry;
	uint32_t target;
	unsigned size;
	unsigned table_number;
	unsigned case_number;
	unsigned imm12;
	unsigned shift12;
	int encodable;

	table = inst->switch_table;
	size = ir_type_size(inst->type);
	first = table->cases[0].value;
	span = table->cases[table->case_count - 1].value - first;

	/* The value is zero-extended into a 64-bit index. */
	index = a64_new_register(isel, A64_CLASS_GPR);
	if (size == 8)
		a64_emit2(isel, A64_MOV, cg_opd_reg(index, 8), cg_opd_reg(value, 8));
	else if (size == 4)
		a64_emit2(isel, A64_UXTW, cg_opd_reg(index, 8), cg_opd_reg(value, 4));
	else if (size == 2)
		a64_emit2(isel, A64_UXTH, cg_opd_reg(index, 4), cg_opd_reg(value, 4));
	else
		a64_emit2(isel, A64_UXTB, cg_opd_reg(index, 4), cg_opd_reg(value, 4));

	/* The first case becomes index 0. */
	if (first != 0) {
		encodable = a64_add_immediate(first, &imm12, &shift12);
		if (encodable) {
			a64_emit3(isel, A64_SUB, cg_opd_reg(index, 8), cg_opd_reg(index, 8), cg_opd_imm((int64_t)first, 8));
		} else {
			minimum = a64_new_register(isel, A64_CLASS_GPR);
			a64_move_constant(isel, minimum, first, 8);
			a64_emit3(isel, A64_SUB, cg_opd_reg(index, 8), cg_opd_reg(index, 8), cg_opd_reg(minimum, 8));
		}
	}

	/* An index above the last case goes to the default; the table is in a block of its own. */
	table_block = a64_new_block(isel);
	encodable = a64_add_immediate(span, &imm12, &shift12);
	if (encodable) {
		a64_emit2(isel, A64_CMP, cg_opd_reg(index, 8), cg_opd_imm((int64_t)span, 8));
	} else {
		limit = a64_new_register(isel, A64_CLASS_GPR);
		a64_move_constant(isel, limit, span, 8);
		a64_emit2(isel, A64_CMP, cg_opd_reg(index, 8), cg_opd_reg(limit, 8));
	}

	a64_emit2(isel, A64_BCOND, cg_opd_imm(A64_CC_HI, 4), cg_opd_block(a64_ir_block(isel, table->default_block)));
	a64_emit1(isel, A64_B, cg_opd_block(table_block));

	/* The table block jumps through the table, which has one entry for every value from the first to the last case. */
	isel->current = table_block;
	table_number = isel->jump_table_count;
	isel->jump_table_count++;
	a64_emit2(isel, A64_JMP_TABLE, cg_opd_reg(index, 8), cg_opd_imm((int64_t)table_number, 4));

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

		a64_emit1(isel, A64_JT_TARGET, cg_opd_block(a64_ir_block(isel, target)));
	}
}

/* Lowers a switch as a chain of compares, each in a block of its own, ending in a jump to the default. */
static void
a64_lower_switch_chain(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	cg_reg value)
{
	const struct ir_switch *table;
	cg_reg compared;
	unsigned size;
	unsigned number;
	uint32_t next_block;
	int64_t constant;

	table = inst->switch_table;
	size = a64_reg_size(inst->type);

	/* A narrow value is zero-extended once, so that the case values (which are zero-extended too) compare equal. */
	compared = value;
	if (inst->type == IR_I8 || inst->type == IR_I16)
		compared = a64_extended(isel, &inst->a[0], inst->type, 0);

	/* Compares the value with each case value in turn, at the width of the value. */
	for (number = 0;
	     number < table->case_count;
	     number++) {
		if (inst->type == IR_I8 || inst->type == IR_I16)
			constant = (int64_t)table->cases[number].value;
		else
			constant = a64_sign_extend(table->cases[number].value, ir_type_size(inst->type));

		a64_emit_compare_constant(isel, compared, constant, size);
		a64_emit2(isel, A64_BCOND, cg_opd_imm(A64_CC_EQ, 4), cg_opd_block(a64_ir_block(isel, table->cases[number].block)));

		/* A mismatch goes on to the next compare, which sits in a new block. */
		if (number + 1 < table->case_count) {
			next_block = a64_new_block(isel);
			a64_emit1(isel, A64_B, cg_opd_block(next_block));
			isel->current = next_block;
		}
	}

	/* No case matched. */
	a64_emit1(isel, A64_B, cg_opd_block(a64_ir_block(isel, table->default_block)));
}

/* Loads a value of size bytes in pieces that do not read past it. */
static void
a64_load_pieces(
	struct a64_isel *isel,
	cg_reg dst,
	const struct cg_operand *address,
	unsigned size)
{
	static const unsigned order[3] = { 4, 2, 1 };
	struct cg_operand piece_memory;
	cg_reg piece_reg;
	uint64_t offset;
	unsigned piece;
	unsigned number;
	unsigned reg_size;
	int first;

	/* A whole register's worth in one instruction. */
	if (size == 8 || size == 4 || size == 2 || size == 1) {
		reg_size = 4;
		if (size == 8)
			reg_size = 8;

		piece_memory = a64_memory_at(isel, address, 0, size);
		a64_emit2(isel, A64_LDR, cg_opd_reg(dst, reg_size), piece_memory);
		return;
	}

	/* Any other size is read as 4, 2 and 1-byte pieces from the low end, shifted into place and joined with or. */
	offset = 0;
	first = 1;
	reg_size = 4;
	if (size > 4)
		reg_size = 8;

	for (number = 0;
	     number < 3;
	     number++) {
		piece = order[number];
		if (size - offset < piece)
			continue;

		/* The first piece goes straight to the destination; it clears the rest of the register. */
		piece_memory = a64_memory_at(isel, address, (int64_t)offset, piece);
		if (first) {
			a64_emit2(isel, A64_LDR, cg_opd_reg(dst, 4), piece_memory);
			first = 0;
		} else {
			piece_reg = a64_new_register(isel, A64_CLASS_GPR);
			a64_emit2(isel, A64_LDR, cg_opd_reg(piece_reg, 4), piece_memory);
			a64_emit3(isel, A64_LSL, cg_opd_reg(piece_reg, reg_size), cg_opd_reg(piece_reg, reg_size), cg_opd_imm((int64_t)(8 * offset), reg_size));
			a64_emit3(isel, A64_ORR, cg_opd_reg(dst, reg_size), cg_opd_reg(dst, reg_size), cg_opd_reg(piece_reg, reg_size));
		}

		offset += piece;
	}
}

/* Stores a value of size bytes in pieces that do not write past it. */
static void
a64_store_pieces(
	struct a64_isel *isel,
	const struct cg_operand *address,
	cg_reg src,
	unsigned size)
{
	static const unsigned order[3] = { 4, 2, 1 };
	struct cg_operand piece_memory;
	cg_reg piece_reg;
	uint64_t offset;
	unsigned piece;
	unsigned number;
	unsigned reg_size;
	int first;

	/* A whole register's worth in one instruction. */
	if (size == 8 || size == 4 || size == 2 || size == 1) {
		reg_size = 4;
		if (size == 8)
			reg_size = 8;

		piece_memory = a64_memory_at(isel, address, 0, size);
		a64_emit2(isel, A64_STR, cg_opd_reg(src, reg_size), piece_memory);
		return;
	}

	/* Any other size is written as 4, 2 and 1-byte pieces from the low end, each shifted down out of the register. */
	offset = 0;
	first = 1;
	reg_size = 4;
	if (size > 4)
		reg_size = 8;

	for (number = 0;
	     number < 3;
	     number++) {
		piece = order[number];
		if (size - offset < piece)
			continue;

		piece_memory = a64_memory_at(isel, address, (int64_t)offset, piece);
		if (first) {
			a64_emit2(isel, A64_STR, cg_opd_reg(src, 4), piece_memory);
			first = 0;
		} else {
			piece_reg = a64_new_register(isel, A64_CLASS_GPR);
			a64_emit3(isel, A64_LSR, cg_opd_reg(piece_reg, reg_size), cg_opd_reg(src, reg_size), cg_opd_imm((int64_t)(8 * offset), reg_size));
			a64_emit2(isel, A64_STR, cg_opd_reg(piece_reg, 4), piece_memory);
		}

		offset += piece;
	}
}

/* Loads one register-sized part of an object in memory into the register the part travels in. */
static void
a64_load_part(
	struct a64_isel *isel,
	cg_reg dst,
	const struct a64_part *part,
	const struct cg_operand *object)
{
	struct cg_operand memory;

	/* A V register part is one member of a floating-point aggregate. */
	if (part->reg >= A64_V0 && part->reg <= A64_V31) {
		memory = a64_memory_at(isel, object, (int64_t)part->value_offset, part->size);
		a64_emit2(isel, A64_LDR_FP, cg_opd_reg(dst, part->size), memory);
		return;
	}

	/* An x register part is up to eight bytes of the object. */
	memory = a64_memory_at(isel, object, (int64_t)part->value_offset, part->size);
	a64_load_pieces(isel, dst, &memory, part->size);
}

/* Stores the register a part travelled in into an object in memory. */
static void
a64_store_part(
	struct a64_isel *isel,
	const struct cg_operand *object,
	const struct a64_part *part,
	cg_reg src)
{
	struct cg_operand memory;

	/* A V register part is one member of a floating-point aggregate. */
	memory = a64_memory_at(isel, object, (int64_t)part->value_offset, part->size);
	if (part->reg >= A64_V0 && part->reg <= A64_V31) {
		a64_emit2(isel, A64_STR_FP, cg_opd_reg(src, part->size), memory);
		return;
	}

	/* An x register part is up to eight bytes of the object. */
	a64_store_pieces(isel, &memory, src, part->size);
}

/* Puts an integer operand into a register that is already chosen, with the shortest instructions. */
void
a64_load_scalar_into(
	struct a64_isel *isel,
	cg_reg dst,
	const struct ir_operand *operand,
	enum ir_type type)
{
	unsigned size;

	size = a64_reg_size(type);

	/* A register is copied. */
	if (operand->kind == IR_OPD_VREG) {
		a64_emit2(isel, A64_MOV, cg_opd_reg(dst, size), cg_opd_reg(isel->vreg_map[operand->u.vreg], size));
		return;
	}

	/* A constant is made in place. */
	if (operand->kind == IR_OPD_IMM) {
		a64_move_constant(isel, dst, operand->u.imm & a64_type_mask(type), size);
		return;
	}

	/* The address of a symbol is made in place. */
	a64_lower_global_address(isel, dst, operand->u.global.symbol, operand->u.global.offset);
}

/* Stores one argument that the calling convention puts on the stack. */
static void
a64_store_stack_argument(
	struct a64_isel *isel,
	const struct ir_call_arg *argument,
	const struct a64_arg_loc *loc,
	cg_reg pointer)
{
	uint64_t mask;
	int is_float;
	struct cg_operand destination;
	struct cg_operand source;
	cg_reg value;
	unsigned size;
	unsigned reg_size;

	/* A large aggregate travels as a pointer to a copy. */
	if (loc->by_reference) {
		destination = a64_memory_base(isel, A64_SP, (int64_t)loc->stack_offset, 8);
		a64_emit2(isel, A64_STR, cg_opd_reg(pointer, 8), destination);
		return;
	}

	/* An aggregate is copied into the outgoing area. */
	if (argument->type == IR_BLK) {
		destination = cg_opd_mem(A64_SP, CG_REG_NONE, 1, (int64_t)loc->stack_offset, 8);
		source = a64_address(isel, &argument->value, 0, 8);
		a64_copy_memory(isel, &destination, &source, argument->agg->size);
		return;
	}

	/* A long double is copied from its slot. */
	if (argument->type == IR_F128) {
		destination = cg_opd_mem(A64_SP, CG_REG_NONE, 1, (int64_t)loc->stack_offset, 16);
		source = cg_opd_slot((uint32_t)isel->f128_slot[argument->value.u.vreg], 0, 16);
		a64_copy_memory(isel, &destination, &source, 16);
		return;
	}

	size = ir_type_size(argument->type);
	is_float = ir_type_is_float(argument->type);

	/* A float or double is stored from its V register. */
	if (is_float) {
		value = isel->vreg_map[argument->value.u.vreg];
		destination = a64_memory_base(isel, A64_SP, (int64_t)loc->stack_offset, size);
		a64_emit2(isel, A64_STR_FP, cg_opd_reg(value, size), destination);
		return;
	}

	/* An integer is stored at its own width; a zero comes from the zero register. */
	reg_size = a64_reg_size(argument->type);
	destination = a64_memory_base(isel, A64_SP, (int64_t)loc->stack_offset, size);
	mask = a64_type_mask(argument->type);
	if (argument->value.kind == IR_OPD_IMM && (argument->value.u.imm & mask) == 0) {
		a64_emit2(isel, A64_STR, cg_opd_reg(A64_XZR, reg_size), destination);
		return;
	}

	value = a64_value(isel, &argument->value, argument->type);
	a64_emit2(isel, A64_STR, cg_opd_reg(value, reg_size), destination);
}

/* Puts one argument that the calling convention puts in registers into them, and notes which. */
static void
a64_place_register_argument(
	struct a64_isel *isel,
	const struct ir_call_arg *argument,
	const struct a64_arg_loc *loc,
	cg_reg pointer,
	unsigned *gpr_mask,
	unsigned *fpr_mask)
{
	int is_float;
	struct cg_operand source;
	unsigned number;
	unsigned size;
	cg_reg reg;

	/* Notes the registers of the parts as read by the call. */
	for (number = 0;
	     number < loc->part_count;
	     number++) {
		reg = loc->parts[number].reg;
		if (reg >= A64_V0 && reg <= A64_V31)
			*fpr_mask |= 1U << (reg - A64_V0);
		else
			*gpr_mask |= 1U << (reg - A64_X0);
	}

	/* A large aggregate travels as the address of its copy. */
	if (loc->by_reference) {
		a64_emit2(isel, A64_MOV, cg_opd_reg(loc->parts[0].reg, 8), cg_opd_reg(pointer, 8));
		return;
	}

	/* An aggregate in registers is loaded part by part. */
	if (argument->type == IR_BLK) {
		source = a64_address(isel, &argument->value, 0, 8);
		for (number = 0;
		     number < loc->part_count;
		     number++)
			a64_load_part(isel, loc->parts[number].reg, &loc->parts[number], &source);

		return;
	}

	/* A long double is loaded whole into a V register. */
	if (argument->type == IR_F128) {
		source = cg_opd_slot((uint32_t)isel->f128_slot[argument->value.u.vreg], 0, 16);
		a64_emit2(isel, A64_LDR_FP, cg_opd_reg(loc->parts[0].reg, 16), source);
		return;
	}

	/* A float or double is copied to its V register. */
	is_float = ir_type_is_float(argument->type);
	if (is_float) {
		size = ir_type_size(argument->type);
		a64_emit2(isel, A64_FMOV, cg_opd_reg(loc->parts[0].reg, size), cg_opd_reg(isel->vreg_map[argument->value.u.vreg], size));
		return;
	}

	/* An integer goes to its x register. */
	a64_load_scalar_into(isel, loc->parts[0].reg, &argument->value, argument->type);
}

/* Takes the result of a call out of the registers it came back in. */
static void
a64_take_call_result(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct a64_arg_loc *ret)
{
	int is_float;
	const struct ir_call *call;
	struct cg_operand destination;
	cg_reg result;
	unsigned number;
	unsigned size;

	call = inst->call;

	/* A call with no result, or whose result the callee wrote to memory, has nothing to take. */
	if (call->ret_type == IR_VOID || ret->indirect_result)
		return;

	/* An aggregate comes back in registers that are stored into the memory the call names. */
	if (call->ret_type == IR_BLK) {
		destination = a64_address(isel, &call->ret_address, 0, 8);
		for (number = 0;
		     number < ret->part_count;
		     number++)
			a64_store_part(isel, &destination, &ret->parts[number], ret->parts[number].reg);

		return;
	}

	/* An unused scalar result is dropped. */
	if (inst->result == 0)
		return;

	/* A long double is stored into the slot of its register. */
	if (call->ret_type == IR_F128) {
		destination = cg_opd_slot((uint32_t)isel->f128_slot[inst->result], 0, 16);
		a64_emit2(isel, A64_STR_FP, cg_opd_reg(A64_V0, 16), destination);
		return;
	}

	/* A float, a double or an integer is copied out of v0 or x0. */
	result = isel->vreg_map[inst->result];
	is_float = ir_type_is_float(call->ret_type);
	if (is_float) {
		size = ir_type_size(call->ret_type);
		a64_emit2(isel, A64_FMOV, cg_opd_reg(result, size), cg_opd_reg(A64_V0, size));
	} else {
		size = a64_reg_size(call->ret_type);
		a64_emit2(isel, A64_MOV, cg_opd_reg(result, size), cg_opd_reg(A64_X0, size));
	}
}

/* Lowers a call by the calling convention. */
static void
a64_lower_call(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_call *call;
	struct a64_call_layout layout;
	struct cg_operand callee;
	struct cg_operand destination;
	struct cg_operand source;
	enum ir_type *types;
	const struct ir_agg **aggs;
	cg_reg *pointers;
	uint32_t copy_slot;
	unsigned count;
	unsigned number;
	unsigned gpr_mask;
	unsigned fpr_mask;
	unsigned uses_x8;
	unsigned align;

	call = inst->call;
	count = call->arg_count;

	/* Lays out the arguments and the result. */
	types = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(enum ir_type), sizeof(enum ir_type));
	aggs = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(const struct ir_agg *), sizeof(const struct ir_agg *));
	pointers = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(cg_reg), sizeof(cg_reg));
	for (number = 0;
	     number < count;
	     number++) {
		types[number] = call->args[number].type;
		aggs[number] = call->args[number].agg;
		pointers[number] = CG_REG_NONE;
	}

	a64_layout_call(count, types, (const struct ir_agg *const *)aggs, call->ret_type, call->ret_agg, isel->arena, &layout);

	/* A large aggregate is copied first, before any argument register is set, since the copy may call the library. */
	for (number = 0;
	     number < count;
	     number++) {
		if (!layout.args[number].by_reference)
			continue;

		/* The copy is aligned as its layout asks, from 8 up to the 16 the stack keeps. */
		align = aggs[number]->abi_align;
		if (align < 8)
			align = 8;

		if (align > 16)
			align = 16;

		copy_slot = cg_slot_new(isel->out, aggs[number]->size, align);
		destination = cg_opd_slot(copy_slot, 0, 8);
		source = a64_address(isel, &call->args[number].value, 0, 8);
		a64_copy_memory(isel, &destination, &source, aggs[number]->size);
		pointers[number] = a64_new_register(isel, A64_CLASS_GPR);
		a64_emit2(isel, A64_ADD, cg_opd_reg(pointers[number], 8), cg_opd_slot(copy_slot, 0, 8));
	}

	/* The stacked arguments are stored before the register ones for the same reason. */
	for (number = 0;
	     number < count;
	     number++) {
		if (layout.args[number].on_stack)
			a64_store_stack_argument(isel, &call->args[number], &layout.args[number], pointers[number]);
	}

	/* The address of a result in memory goes in x8. */
	uses_x8 = 0;
	if (layout.ret.indirect_result) {
		a64_load_scalar_into(isel, A64_X8, &call->ret_address, IR_I64);
		uses_x8 = 1;
	}

	/* The register arguments. */
	gpr_mask = 0;
	fpr_mask = 0;
	for (number = 0;
	     number < count;
	     number++) {
		if (layout.args[number].on_stack || layout.args[number].cls.kind == A64_ARG_NONE)
			continue;

		a64_place_register_argument(isel, &call->args[number], &layout.args[number], pointers[number], &gpr_mask, &fpr_mask);
	}

	/* The callee is a symbol or a register. */
	if (call->callee.kind == IR_OPD_GLOBAL)
		callee = cg_opd_sym(call->callee.u.global.symbol + 1, call->callee.u.global.offset, CG_REF_CALL);
	else
		callee = cg_opd_reg(isel->vreg_map[call->callee.u.vreg], 8);

	a64_emit_call(isel, callee, gpr_mask, fpr_mask, uses_x8, layout.stack_bytes);

	/* The result. */
	a64_take_call_result(isel, inst, &layout.ret);
}

/* Lowers a return by the calling convention. */
static void
a64_lower_return(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	int is_float;
	const struct ir_func *func;
	const struct a64_arg_loc *ret;
	struct cg_operand destination;
	struct cg_operand source;
	cg_reg value;
	unsigned number;
	unsigned x_count;
	unsigned v_count;
	unsigned size;

	func = isel->func;
	ret = &isel->params.ret;
	x_count = 0;
	v_count = 0;
	is_float = ir_type_is_float(func->ret_type);

	if (func->ret_type == IR_VOID) {
		/* Nothing is returned. */
	} else if (func->ret_type == IR_BLK) {
		/* An aggregate is copied to the caller's memory or loaded into the result registers. */
		source = a64_address(isel, &inst->a[0], 0, 8);
		if (ret->indirect_result) {
			destination = cg_opd_mem(isel->indirect_result, CG_REG_NONE, 1, 0, 8);
			a64_copy_memory(isel, &destination, &source, func->ret_agg->size);
		} else {
			for (number = 0;
			     number < ret->part_count;
			     number++) {
				a64_load_part(isel, ret->parts[number].reg, &ret->parts[number], &source);
				if (ret->parts[number].reg >= A64_V0)
					v_count++;
				else
					x_count++;
			}
		}
	} else if (func->ret_type == IR_F128) {
		/* A long double is loaded whole into v0. */
		source = cg_opd_slot((uint32_t)isel->f128_slot[inst->a[0].u.vreg], 0, 16);
		a64_emit2(isel, A64_LDR_FP, cg_opd_reg(A64_V0, 16), source);
		v_count = 1;
	} else if (is_float) {
		/* A float or double goes to v0. */
		size = ir_type_size(func->ret_type);
		value = isel->vreg_map[inst->a[0].u.vreg];
		a64_emit2(isel, A64_FMOV, cg_opd_reg(A64_V0, size), cg_opd_reg(value, size));
		v_count = 1;
	} else {
		/* An integer goes to x0. */
		a64_load_scalar_into(isel, A64_X0, &inst->a[0], func->ret_type);
		x_count = 1;
	}

	/* The return reads the registers the result is in. */
	a64_emit1(isel, A64_RET, cg_opd_imm((int64_t)(x_count | (v_count << 4)), 4));
}

/* Lowers va_start: fills the five fields of the va_list over the save areas and the first unnamed stacked argument. */
static void
a64_lower_vastart(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand list;
	struct cg_operand field;
	cg_reg address;
	cg_reg offsets;
	int32_t entry_slot;
	int64_t gr_offs;
	int64_t vr_offs;

	/* Only a variadic function has save areas to start from. */
	if (isel->gr_save_slot < 0) {
		zc_error(isel->diag, &inst->loc, "va_start in a function that is not variadic");
		return;
	}

	list = a64_address(isel, &inst->a[0], 0, 8);

	/* The next stacked argument follows the named ones that the caller put on the stack. */
	entry_slot = a64_entry_args_slot(isel);
	address = a64_new_register(isel, A64_CLASS_GPR);
	a64_emit2(isel, A64_ADD, cg_opd_reg(address, 8), cg_opd_slot((uint32_t)entry_slot, (int64_t)isel->params.nsaa, 8));
	field = a64_memory_at(isel, &list, A64_VA_STACK, 8);
	a64_emit2(isel, A64_STR, cg_opd_reg(address, 8), field);

	/* The tops of the two save areas, which the negative offsets count back from. */
	address = a64_new_register(isel, A64_CLASS_GPR);
	a64_emit2(isel, A64_ADD, cg_opd_reg(address, 8), cg_opd_slot((uint32_t)isel->gr_save_slot, A64_GR_SAVE_SIZE, 8));
	field = a64_memory_at(isel, &list, A64_VA_GR_TOP, 8);
	a64_emit2(isel, A64_STR, cg_opd_reg(address, 8), field);

	field = a64_memory_at(isel, &list, A64_VA_VR_TOP, 8);
	if (isel->vr_save_slot < 0) {
		a64_emit2(isel, A64_STR, cg_opd_reg(A64_XZR, 8), field);
	} else {
		address = a64_new_register(isel, A64_CLASS_GPR);
		a64_emit2(isel, A64_ADD, cg_opd_reg(address, 8), cg_opd_slot((uint32_t)isel->vr_save_slot, A64_VR_SAVE_SIZE, 8));
		a64_emit2(isel, A64_STR, cg_opd_reg(address, 8), field);
	}

	/* How far below the tops the first unnamed register argument is saved: what the named ones left of each save area, negated. */
	gr_offs = -(int64_t)(8 - isel->params.gpr_used) * 8;
	vr_offs = -(int64_t)(8 - isel->params.fpr_used) * 16;
	if (isel->vr_save_slot < 0)
		vr_offs = 0;

	field = a64_memory_at(isel, &list, A64_VA_GR_OFFS, 4);
	if (gr_offs == 0) {
		a64_emit2(isel, A64_STR, cg_opd_reg(A64_XZR, 4), field);
	} else {
		offsets = a64_new_register(isel, A64_CLASS_GPR);
		a64_move_constant(isel, offsets, (uint64_t)gr_offs & 0xffffffffU, 4);
		a64_emit2(isel, A64_STR, cg_opd_reg(offsets, 4), field);
	}

	field = a64_memory_at(isel, &list, A64_VA_VR_OFFS, 4);
	if (vr_offs == 0) {
		a64_emit2(isel, A64_STR, cg_opd_reg(A64_XZR, 4), field);
	} else {
		offsets = a64_new_register(isel, A64_CLASS_GPR);
		a64_move_constant(isel, offsets, (uint64_t)vr_offs & 0xffffffffU, 4);
		a64_emit2(isel, A64_STR, cg_opd_reg(offsets, 4), field);
	}
}

/*
 * Reads the value a va_arg names from memory the arguments are in: a scalar into the result, an aggregate into the
 * object the instruction names, a large aggregate through the pointer that was passed in its place.
 */
static void
a64_va_take_value(
	struct a64_isel *isel,
	const struct ir_inst *inst,
	const struct a64_classification *cls,
	const struct cg_operand *source,
	const struct cg_operand *dest)
{
	int is_float;
	struct cg_operand memory;
	struct cg_operand slot_memory;
	cg_reg pointer;
	cg_reg result;
	unsigned size;

	/* A large aggregate was passed as a pointer to a copy, which is copied to the object. */
	if (cls->kind == A64_ARG_INDIRECT) {
		pointer = a64_new_register(isel, A64_CLASS_GPR);
		memory = a64_memory_at(isel, source, 0, 8);
		a64_emit2(isel, A64_LDR, cg_opd_reg(pointer, 8), memory);
		memory = cg_opd_mem(pointer, CG_REG_NONE, 1, 0, 8);
		a64_copy_memory(isel, dest, &memory, inst->agg->size);
		return;
	}

	/* An aggregate in registers or on the stack is copied as it lies in memory. */
	if (inst->type == IR_BLK) {
		memory = a64_memory_at(isel, source, 0, 8);
		a64_copy_memory(isel, dest, &memory, inst->agg->size);
		return;
	}

	/* A long double is copied to the slot of its register. */
	if (inst->type == IR_F128) {
		slot_memory = cg_opd_slot((uint32_t)isel->f128_slot[inst->result], 0, 16);
		memory = a64_memory_at(isel, source, 0, 8);
		a64_copy_memory(isel, &slot_memory, &memory, 16);
		return;
	}

	/* A float, a double or an integer is loaded into the result. */
	size = ir_type_size(inst->type);
	result = isel->vreg_map[inst->result];
	memory = a64_memory_at(isel, source, 0, size);
	is_float = ir_type_is_float(inst->type);
	if (is_float)
		a64_emit2(isel, A64_LDR_FP, cg_opd_reg(result, size), memory);
	else
		a64_emit2(isel, A64_LDR, cg_opd_reg(result, a64_reg_size(inst->type)), memory);
}

/* Lowers va_arg: the argument comes from the register save area the list points to while it holds one, else from the stack. */
static void
a64_lower_vaarg(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	struct a64_classification cls;
	struct cg_operand list;
	struct cg_operand dest;
	struct cg_operand field;
	struct cg_operand source;
	struct cg_operand member_source;
	struct cg_operand member_dest;
	cg_reg offs;
	cg_reg start;
	cg_reg next;
	cg_reg top;
	cg_reg wide;
	cg_reg address;
	cg_reg stack_pointer;
	cg_reg advanced;
	cg_reg rounded;
	uint32_t reg_block;
	uint32_t take_block;
	uint32_t stack_block;
	uint32_t merge_block;
	int64_t offs_field;
	int64_t top_field;
	int64_t step;
	int64_t advance;
	unsigned number;
	int uses_vr;

	a64_classify(inst->type, inst->agg, &cls);

	/*
	 * The va_list, and the object an aggregate goes to, are addressed once for every path. The list may have been started by another function, so
	 * only its own fields are used, never the save areas of this function.
	 */
	list = a64_address(isel, &inst->a[0], 0, 8);
	dest = cg_opd_none();
	if (inst->type == IR_BLK)
		dest = a64_address(isel, &inst->a[1], 0, 8);

	/* A floating-point argument comes from the V save area, 16 bytes a register; any other from the x one, 8 bytes. */
	uses_vr = (cls.kind == A64_ARG_FPR || cls.kind == A64_ARG_HFA);
	offs_field = A64_VA_GR_OFFS;
	top_field = A64_VA_GR_TOP;
	step = 8 * (int64_t)cls.reg_count;
	if (uses_vr) {
		offs_field = A64_VA_VR_OFFS;
		top_field = A64_VA_VR_TOP;
		step = 16 * (int64_t)cls.reg_count;
	}

	reg_block = a64_new_block(isel);
	take_block = a64_new_block(isel);
	stack_block = a64_new_block(isel);
	merge_block = a64_new_block(isel);

	/* A negative offset means saved registers are left; zero or more means the arguments are on the stack. */
	offs = a64_new_register(isel, A64_CLASS_GPR);
	field = a64_memory_at(isel, &list, offs_field, 4);
	a64_emit2(isel, A64_LDR, cg_opd_reg(offs, 4), field);
	a64_emit2(isel, A64_CMP, cg_opd_reg(offs, 4), cg_opd_imm(0, 4));
	a64_emit2(isel, A64_BCOND, cg_opd_imm(A64_CC_GE, 4), cg_opd_block(stack_block));
	a64_emit1(isel, A64_B, cg_opd_block(reg_block));

	/* The registers: take the next offset, and fall back to the stack when the argument does not fit in what is left. */
	isel->current = reg_block;
	start = offs;
	if (!uses_vr && cls.align >= 16) {
		start = a64_new_register(isel, A64_CLASS_GPR);
		a64_emit3(isel, A64_ADD, cg_opd_reg(start, 4), cg_opd_reg(offs, 4), cg_opd_imm(15, 4));
		a64_emit3(isel, A64_AND, cg_opd_reg(start, 4), cg_opd_reg(start, 4), cg_opd_imm((int64_t)0xfffffff0UL, 4));
	}

	next = a64_new_register(isel, A64_CLASS_GPR);
	a64_emit3(isel, A64_ADD, cg_opd_reg(next, 4), cg_opd_reg(start, 4), cg_opd_imm(step, 4));
	field = a64_memory_at(isel, &list, offs_field, 4);
	a64_emit2(isel, A64_STR, cg_opd_reg(next, 4), field);
	a64_emit2(isel, A64_CMP, cg_opd_reg(next, 4), cg_opd_imm(0, 4));
	a64_emit2(isel, A64_BCOND, cg_opd_imm(A64_CC_GT, 4), cg_opd_block(stack_block));
	a64_emit1(isel, A64_B, cg_opd_block(take_block));

	/* The argument is in the save area, below its top by the offset. */
	isel->current = take_block;
	top = a64_new_register(isel, A64_CLASS_GPR);
	field = a64_memory_at(isel, &list, top_field, 8);
	a64_emit2(isel, A64_LDR, cg_opd_reg(top, 8), field);
	wide = a64_new_register(isel, A64_CLASS_GPR);
	a64_emit2(isel, A64_SXTW, cg_opd_reg(wide, 8), cg_opd_reg(start, 4));
	address = a64_new_register(isel, A64_CLASS_GPR);
	a64_emit3(isel, A64_ADD, cg_opd_reg(address, 8), cg_opd_reg(top, 8), cg_opd_reg(wide, 8));
	source = cg_opd_mem(address, CG_REG_NONE, 1, 0, 8);
	if (cls.kind == A64_ARG_HFA) {
		/* The members of a floating-point aggregate are 16 bytes apart in the save area and are gathered into the object. */
		for (number = 0;
		     number < cls.reg_count;
		     number++) {
			member_source = a64_memory_at(isel, &source, 16 * (int64_t)number, cls.member_size);
			member_dest = a64_memory_at(isel, &dest, (int64_t)number * (int64_t)cls.member_size, cls.member_size);
			a64_copy_memory(isel, &member_dest, &member_source, cls.member_size);
		}
	} else {
		a64_va_take_value(isel, inst, &cls, &source, &dest);
	}

	a64_emit1(isel, A64_B, cg_opd_block(merge_block));

	/* The stack: the next argument is where the stack pointer of the list says, rounded up for a 16-byte one. */
	isel->current = stack_block;
	stack_pointer = a64_new_register(isel, A64_CLASS_GPR);
	field = a64_memory_at(isel, &list, A64_VA_STACK, 8);
	a64_emit2(isel, A64_LDR, cg_opd_reg(stack_pointer, 8), field);
	if (cls.align > 8) {
		rounded = a64_new_register(isel, A64_CLASS_GPR);
		a64_emit3(isel, A64_ADD, cg_opd_reg(rounded, 8), cg_opd_reg(stack_pointer, 8), cg_opd_imm(15, 8));
		a64_emit3(isel, A64_AND, cg_opd_reg(rounded, 8), cg_opd_reg(rounded, 8), cg_opd_imm(-16, 8));
		stack_pointer = rounded;
	}

	source = cg_opd_mem(stack_pointer, CG_REG_NONE, 1, 0, 8);
	a64_va_take_value(isel, inst, &cls, &source, &dest);

	/* The stack pointer moves past the argument, which takes whole eight-byte words. */
	advance = (int64_t)cg_align_up(cls.size, 8);
	if (cls.kind == A64_ARG_INDIRECT)
		advance = 8;

	advanced = a64_new_register(isel, A64_CLASS_GPR);
	a64_emit3(isel, A64_ADD, cg_opd_reg(advanced, 8), cg_opd_reg(stack_pointer, 8), cg_opd_imm(advance, 8));
	field = a64_memory_at(isel, &list, A64_VA_STACK, 8);
	a64_emit2(isel, A64_STR, cg_opd_reg(advanced, 8), field);
	a64_emit1(isel, A64_B, cg_opd_block(merge_block));

	/* The rest of the function goes on in the block both paths join. */
	isel->current = merge_block;
}

/* Lowers the save of the stack position (C99) */
static void
a64_lower_stacksave(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;

	/* The position is the stack pointer itself. */
	result = isel->vreg_map[inst->result];
	a64_emit1(isel, A64_MOV_FROM_SP, cg_opd_reg(result, 8));

	/* The frame is addressed from x29 because sp moves. */
	isel->out->needs_frame_pointer = 1;
}

/* Lowers the restore of a stack position (C99) */
static void
a64_lower_stackrestore(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg position;

	/* The stack pointer takes the position that was saved, which frees every block taken since. */
	position = a64_value(isel, &inst->a[0], IR_I64);
	a64_emit1(isel, A64_MOV_TO_SP, cg_opd_reg(position, 8));

	/* The frame is addressed from x29 because sp moves. */
	isel->out->needs_frame_pointer = 1;
}

/*
 * Lowers the address of a thread-local symbol by the TLS model (C11)
 *
 * A module that may go into a shared object calls __tls_get_addr (general-dynamic).  An executable reads the thread
 * pointer: a symbol it defines is a fixed offset from it (local-exec) and any other is an offset loaded from the
 * GOT (initial-exec).
 *
 * Procedure referenced: [AAELF64] 2026Q3, "Thread-Local Storage" (the local-exec, initial-exec and general-dynamic
 * code sequences and their relocations); [ARMARM] MRS (TPIDR_EL0 is the user thread pointer).
 */
static void
a64_lower_tls_address(
	struct a64_isel *isel,
	cg_reg result,
	uint32_t symbol,
	int64_t offset)
{
	const struct ir_symbol *definition;
	cg_reg pointer;

	/* General-dynamic: the call leaves the address in x0, and the offset is added after it. */
	if (isel->module->may_be_shared) {
		a64_emit1(isel, A64_TLS_GD, cg_opd_sym(symbol + 1, 0, CG_REF_TLS_GD));
		isel->out->has_calls = 1;
		a64_emit2(isel, A64_MOV, cg_opd_reg(result, 8), cg_opd_reg(A64_X0, 8));
		if (offset != 0)
			a64_add_constant(isel, result, result, offset);
		return;
	}

	/* Local-exec: the symbol is this module's, so its offset from the thread pointer is known at link time. */
	pointer = a64_new_register(isel, A64_CLASS_GPR);
	definition = ir_symbol_at(isel->module, symbol);
	if (definition->defined) {
		a64_emit1(isel, A64_MRS_TP, cg_opd_reg(pointer, 8));
		a64_emit3(isel, A64_TLS_LE, cg_opd_reg(result, 8), cg_opd_reg(pointer, 8), cg_opd_sym(symbol + 1, offset, CG_REF_TLS_LE));
		return;
	}

	/* Initial-exec: the offset is loaded from the symbol's GOT slot and added to the thread pointer. */
	a64_emit2(isel, A64_TLS_IE, cg_opd_reg(result, 8), cg_opd_sym(symbol + 1, 0, CG_REF_TLS_IE));
	a64_emit1(isel, A64_MRS_TP, cg_opd_reg(pointer, 8));
	a64_emit3(isel, A64_ADD, cg_opd_reg(result, 8), cg_opd_reg(result, 8), cg_opd_reg(pointer, 8));
	if (offset != 0)
		a64_add_constant(isel, result, result, offset);
}

/*
 * Lowers an atomic load (C11)
 *
 * A relaxed load is a plain load (an aligned access of one to eight bytes is single-copy atomic); any stronger order
 * is a load-acquire, which also orders a sequentially consistent load after an earlier store-release.
 *
 * Procedure referenced: [ARMARM] B2.2 "Memory access" (single-copy atomicity) and LDAR (Load-Acquire Register).
 */
static void
a64_lower_atomic_load(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand memory;
	cg_reg result;
	cg_reg address;
	uint32_t opcode;

	result = isel->vreg_map[inst->result];
	address = a64_value(isel, &inst->a[0], IR_I64);
	memory = cg_opd_mem(address, CG_REG_NONE, 1, 0, ir_type_size(inst->type));

	/* A relaxed load needs no ordering. */
	opcode = A64_LDAR;
	if (inst->order == IR_ORDER_RELAXED)
		opcode = A64_LDR;

	a64_emit2(isel, opcode, cg_opd_reg(result, a64_reg_size(inst->type)), memory);
}

/*
 * Lowers an atomic store (C11)
 *
 * A relaxed store is a plain store; a release or sequentially consistent store is a store-release.
 *
 * Procedure referenced: [ARMARM] B2.2 "Memory access" and STLR (Store-Release Register).
 */
static void
a64_lower_atomic_store(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand memory;
	cg_reg address;
	cg_reg value;
	uint32_t opcode;
	unsigned size;

	address = a64_value(isel, &inst->a[0], IR_I64);
	memory = cg_opd_mem(address, CG_REG_NONE, 1, 0, ir_type_size(inst->type));
	size = a64_reg_size(inst->type);

	/* A relaxed store needs no ordering. */
	opcode = A64_STLR;
	if (inst->order == IR_ORDER_RELAXED)
		opcode = A64_STR;

	/* A zero is stored from the zero register. */
	if (inst->a[1].kind == IR_OPD_IMM && (inst->a[1].u.imm & a64_type_mask(inst->type)) == 0) {
		a64_emit2(isel, opcode, cg_opd_reg(A64_XZR, size), memory);
		return;
	}

	/* Any other value is a register. */
	value = a64_value(isel, &inst->a[1], inst->type);
	a64_emit2(isel, opcode, cg_opd_reg(value, size), memory);
}

/*
 * Lowers an atomic read-modify-write (C11)
 *
 * The exclusive-load and store loop is one pseudo-instruction that works in fixed registers, so that no spill code
 * can come between the load-exclusive and the store-exclusive: x9 holds the address, x10 the operand, x12 gets the
 * old value, and x13 and x15 are the new value and the status.  The loop is the same for every memory order (the
 * acquire-release pair is enough for sequential consistency).
 *
 * Procedure referenced: [ARMARM] B2.9 "Synchronization and semaphores" (Load-Exclusive and Store-Exclusive) and B2.3
 * "Memory ordering" (Load-Acquire and Store-Release).
 */
static void
a64_lower_atomic_rmw(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_inst *loop;
	cg_reg address;
	cg_reg value;
	cg_reg result;
	unsigned size;

	address = a64_value(isel, &inst->a[0], IR_I64);
	value = a64_value(isel, &inst->a[1], inst->type);
	size = a64_reg_size(inst->type);

	/* The address and the operand go to the registers the loop uses. */
	a64_emit2(isel, A64_MOV, cg_opd_reg(A64_X9, 8), cg_opd_reg(address, 8));
	a64_emit2(isel, A64_MOV, cg_opd_reg(A64_X10, 8), cg_opd_reg(value, 8));

	/* The loop carries the operation, and the width of the access in the size of its operand. */
	loop = a64_append(isel, A64_ATOMIC_RMW_LOOP, 1);
	loop->op[0] = cg_opd_imm((int64_t)inst->rmw_op, ir_type_size(inst->type));

	/* The old value is the result. */
	if (inst->result != 0) {
		result = isel->vreg_map[inst->result];
		a64_emit2(isel, A64_MOV, cg_opd_reg(result, size), cg_opd_reg(A64_X12, size));
	}
}

/*
 * Lowers a compare-and-exchange (C11)
 *
 * The expected value is read from its place before the loop.  The loop stores the new value when the old one is
 * equal; afterwards the result is the comparison, and a failed exchange writes the old value back into the place of
 * the expected one.  The narrow values are extended before the comparison, as the loop reads them zero-extended.
 *
 * Procedure referenced: [ARMARM] B2.9 "Synchronization and semaphores" (Load-Exclusive, Store-Exclusive and CLREX);
 * [C17] 7.17.7.4 (the strong compare-and-exchange).
 */
static void
a64_lower_cmpxchg(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_inst *loop;
	struct cg_operand expected_place;
	cg_reg object;
	cg_reg expected;
	cg_reg desired;
	cg_reg result;
	cg_reg old;
	uint32_t store_block;
	uint32_t done_block;
	unsigned access;
	unsigned size;

	object = a64_value(isel, &inst->a[0], IR_I64);
	expected = a64_value(isel, &inst->a[1], IR_I64);
	desired = a64_value(isel, &inst->a[2], inst->type);
	access = ir_type_size(inst->type);
	size = a64_reg_size(inst->type);
	expected_place = cg_opd_mem(expected, CG_REG_NONE, 1, 0, access);

	/* The object's address, the expected value and the new value go to the registers the loop uses. */
	a64_emit2(isel, A64_MOV, cg_opd_reg(A64_X9, 8), cg_opd_reg(object, 8));
	a64_emit2(isel, A64_LDR, cg_opd_reg(A64_X10, size), expected_place);
	a64_emit2(isel, A64_MOV, cg_opd_reg(A64_X11, 8), cg_opd_reg(desired, 8));

	/* The loop carries the width of the access in the size of its operand. */
	loop = a64_append(isel, A64_CMPXCHG_LOOP, 1);
	loop->op[0] = cg_opd_imm(0, access);

	/* A byte or a halfword is compared as a whole word. */
	if (access == 1) {
		a64_emit2(isel, A64_UXTB, cg_opd_reg(A64_X12, 4), cg_opd_reg(A64_X12, 4));
		a64_emit2(isel, A64_UXTB, cg_opd_reg(A64_X10, 4), cg_opd_reg(A64_X10, 4));
	} else if (access == 2) {
		a64_emit2(isel, A64_UXTH, cg_opd_reg(A64_X12, 4), cg_opd_reg(A64_X12, 4));
		a64_emit2(isel, A64_UXTH, cg_opd_reg(A64_X10, 4), cg_opd_reg(A64_X10, 4));
	}

	/* The result is whether the old value was the expected one. */
	old = a64_new_register(isel, A64_CLASS_GPR);
	a64_emit2(isel, A64_CMP, cg_opd_reg(A64_X12, size), cg_opd_reg(A64_X10, size));
	if (inst->result != 0) {
		result = isel->vreg_map[inst->result];
		a64_emit2(isel, A64_CSET, cg_opd_reg(result, 4), cg_opd_imm(A64_CC_EQ, 4));
	}

	a64_emit2(isel, A64_MOV, cg_opd_reg(old, size), cg_opd_reg(A64_X12, size));

	/* A failed exchange writes the old value where the expected one was. */
	store_block = a64_new_block(isel);
	done_block = a64_new_block(isel);
	a64_emit2(isel, A64_BCOND, cg_opd_imm(A64_CC_EQ, 4), cg_opd_block(done_block));
	a64_emit1(isel, A64_B, cg_opd_block(store_block));

	isel->current = store_block;
	a64_emit2(isel, A64_STR, cg_opd_reg(old, size), expected_place);
	a64_emit1(isel, A64_B, cg_opd_block(done_block));

	/* The rest of the function goes on in the block both paths join. */
	isel->current = done_block;
}

/*
 * Lowers a fence (C11)
 *
 * An acquire fence orders earlier loads before later loads and stores, so a load barrier is enough; a release,
 * acquire-release or sequentially consistent fence needs the full barrier.  A relaxed fence and a signal fence only
 * constrain the compiler, and the lowering writes no instruction for them.
 *
 * Procedure referenced: [ARMARM] B2.3 "Memory ordering" and DMB (the ISH and ISHLD options); [C17] 7.17.4.
 */
static void
a64_lower_fence(
	struct a64_isel *isel,
	const struct ir_inst *inst)
{
	/* A signal fence and a relaxed fence order nothing between processors. */
	if ((inst->flags & IR_FLAG_SIGNAL_FENCE) != 0)
		return;

	if (inst->order == IR_ORDER_RELAXED)
		return;

	/* The load barrier is option 1 and the full barrier option 0. */
	if (inst->order == IR_ORDER_ACQUIRE || inst->order == IR_ORDER_CONSUME)
		a64_emit1(isel, A64_DMB, cg_opd_imm(1, 4));
	else
		a64_emit1(isel, A64_DMB, cg_opd_imm(0, 4));
}
