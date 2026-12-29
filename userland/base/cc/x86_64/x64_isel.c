/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction selection for x86_64: IR into MIR over virtual registers.
 *
 * Values that the calling convention or an instruction fixes in a register
 * (arguments, results, the dividend of div, shift counts) are copied into
 * that physical register right around the instruction; two-address
 * instructions copy their first source into the destination first.  A
 * comparison followed by the branch on it becomes one cmp and jcc.
 * Addresses of external data go through the GOT and calls to external
 * functions through the PLT.
 *
 * Every MIR block of a function is a straight run ending in terminators.
 * Block 0 is the entry, which copies the parameters out of their ABI
 * locations and jumps to the MIR block of IR block 0; IR block i is MIR
 * block i + 1, and the blocks a lowering needs on the way (va_arg, switch)
 * follow them.
 *
 * Operands are written destination first.  A virtual register is as wide as
 * the machine register; the size of an operand is the width of the access.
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
#include "x86_64/x64.h"

/* A copy or fill of at most this many bytes is written out inline; a larger one calls memcpy or memset. */
#define X64_INLINE_BLOCK_LIMIT		128U

/* The size of the register save area of a variadic function: six general registers and eight XMM registers. */
#define X64_SAVE_AREA_SIZE		176U

/* Where the XMM registers start in the register save area, which is also where the general registers end. */
#define X64_SAVE_AREA_SSE_OFFSET	48U

/* The size of a va_list object. */
#define X64_VA_LIST_SIZE		24U

/* A byte repeated into all eight bytes of a register, which times a byte value fills memory with it. */
#define X64_BYTE_ONES			(((uint64_t)0x01010101UL << 32) | (uint64_t)0x01010101UL)

/* The most values a jump table may have, and the largest span of case values it may cover. */
#define X64_JUMP_TABLE_LIMIT		65536U

/* The alignment the frame keeps for its slots: rbp is a multiple of 16, and so is every slot offset from it. */
#define X64_SLOT_ALIGN			16U

/*
 * The general registers of the integer arguments, in order: rdi, rsi, rdx,
 * rcx, r8, r9.
 *
 * Values referenced: [X64] 1.0, 3.2.3 "Parameter Passing" (the INTEGER register sequence).
 */
static const cg_reg x64_gp_argument_registers[6] = {
	X64_RDI, X64_RSI, X64_RDX, X64_RCX, X64_R8, X64_R9
};

/*
 * The XMM registers of the floating arguments: xmm0 to xmm7.
 *
 * Values referenced: [X64] 1.0, 3.2.3 "Parameter Passing" (the SSE register sequence).
 */
static const cg_reg x64_sse_argument_registers[8] = {
	X64_XMM0, X64_XMM1, X64_XMM2, X64_XMM3, X64_XMM4, X64_XMM5, X64_XMM6, X64_XMM7
};

/*
 * The registers every call destroys (caller-saved), CG_REG_NONE-terminated:
 * rax, rcx, rdx, rsi, rdi, r8 to r11 and every XMM register.
 *
 * Values referenced: [X64] 1.0, 3.2.1 "Registers and the Stack Frame" (Figure 3.4: which registers
 * a function preserves).
 */
static const cg_reg x64_call_clobbers[] = {
	X64_RAX, X64_RCX, X64_RDX, X64_RSI, X64_RDI, X64_R8, X64_R9, X64_R10, X64_R11,
	X64_XMM0, X64_XMM1, X64_XMM2, X64_XMM3, X64_XMM4, X64_XMM5, X64_XMM6, X64_XMM7,
	X64_XMM8, X64_XMM9, X64_XMM10, X64_XMM11, X64_XMM12, X64_XMM13, X64_XMM14, X64_XMM15,
	CG_REG_NONE
};

/*
 * The registers a call may write as results: rax, rdx, xmm0, xmm1.
 *
 * Values referenced: [X64] 1.0, 3.2.3 "Returning of Values" (rax, rdx, xmm0, xmm1).
 */
static const cg_reg x64_call_results[] = {
	X64_RAX, X64_RDX, X64_XMM0, X64_XMM1, CG_REG_NONE
};

/*
 * The implicit uses of a call, by general argument count (0..6), SSE
 * argument count (0..8) and whether %al is passed (0..1), each
 * CG_REG_NONE-terminated.  Filled once by x64_init_call_tables; zero (an
 * empty list) until then.
 */
static cg_reg x64_call_uses[7][9][2][16];

/*
 * The implicit uses of a call of the Microsoft convention, by the mask of the
 * slots that carry an argument in rcx, rdx, r8 and r9 (bits 0 to 3) and the
 * mask of those in xmm0 to xmm3, each terminated.  Filled once by
 * x64_init_call_tables.
 */
static cg_reg x64_call_uses_ms[16][16][9];

/*
 * The registers that carry the first four slots in the Microsoft convention.
 *
 * Values referenced: Microsoft "x64 calling convention" (parameter passing).
 */
static const cg_reg x64_ms_gp_argument_registers[4] = {
	X64_RCX, X64_RDX, X64_R8, X64_R9
};

/* The vector registers that carry the first four slots in the Microsoft convention. */
static const cg_reg x64_ms_sse_argument_registers[4] = {
	X64_XMM0, X64_XMM1, X64_XMM2, X64_XMM3
};

/* The bit of the packed operand of a call that says the Microsoft convention. */
#define X64_CALL_MS_BIT		9U

/*
 * The implicit uses of a return, by the mask of rax (1), rdx (2), xmm0 (4)
 * and xmm1 (8), each terminated.  Filled once by x64_init_call_tables.
 */
static cg_reg x64_return_uses[16][5];

/*
 * Whether x64_init_call_tables has filled the two tables above: 0 until the
 * first call of x64_lower_function or x64_operand_info, which fill them for
 * the rest of the run.  The tables depend on nothing else, so the result is
 * the same whoever fills them first.
 */
static int x64_call_tables_ready;

/*
 * The general registers allocation may use, in preference order: the
 * caller-saved ones first so that a leaf function saves nothing.  rsp and rbp
 * are the stack and frame pointers; r10 and r11 are the spill scratch registers.
 */
static const cg_reg x64_gpr_allocatable[] = {
	X64_RAX, X64_RCX, X64_RDX, X64_RSI, X64_RDI, X64_R8, X64_R9,
	X64_RBX, X64_R12, X64_R13, X64_R14, X64_R15,
	CG_REG_NONE
};

/*
 * The general registers that have a high byte (%bh, %dh, %ch, %ah), in the
 * order an inline assembly operand that needs one takes them: rbx, which the
 * other operands want last, comes first, and rax, which they want first, last.
 */
static const cg_reg x64_gpr_high_byte[] = {
	X64_RBX, X64_RDX, X64_RCX, X64_RAX, CG_REG_NONE
};

/* The two general registers reserved for spill reloads. */
static const cg_reg x64_gpr_scratch[] = {
	X64_R10, X64_R11, CG_REG_NONE
};

/* The XMM registers allocation may use, in preference order. */
static const cg_reg x64_xmm_allocatable[] = {
	X64_XMM0, X64_XMM1, X64_XMM2, X64_XMM3, X64_XMM4, X64_XMM5, X64_XMM6, X64_XMM7,
	X64_XMM8, X64_XMM9, X64_XMM10, X64_XMM11, X64_XMM12, X64_XMM13,
	CG_REG_NONE
};

/* The two XMM registers reserved for spill reloads. */
static const cg_reg x64_xmm_scratch[] = {
	X64_XMM14, X64_XMM15, CG_REG_NONE
};

/*
 * The register classes: general registers and XMM registers.  Only rbx and
 * r12 to r15 survive a call; a spilled XMM value is one float or double, so
 * it takes 8 bytes.
 *
 * Values referenced: [X64] 1.0, 3.2.1 (Figure 3.4: rbx, rbp, r12 to r15 are callee-saved).
 */
static const struct cg_reg_class x64_classes[2] = {
	{ "gpr", 8, x64_gpr_allocatable, x64_gpr_scratch,
	  ((uint64_t)1 << X64_RBX) | ((uint64_t)1 << X64_R12) | ((uint64_t)1 << X64_R13) |
	  ((uint64_t)1 << X64_R14) | ((uint64_t)1 << X64_R15) },
	{ "xmm", 8, x64_xmm_allocatable, x64_xmm_scratch, 0 }
};

/*
 * IR integer comparison condition (enum ir_cond from IR_EQ) -> x86 condition code.
 *
 * Values referenced: [SDM1] Vol.1 appendix B "EFLAGS Condition Codes" (E, NE, L, LE, G, GE, B, BE, A, AE).
 */
static const unsigned char x64_icmp_condition[10] = {
	X64_CC_E, X64_CC_NE, X64_CC_L, X64_CC_LE, X64_CC_G, X64_CC_GE,
	X64_CC_B, X64_CC_BE, X64_CC_A, X64_CC_AE
};

/*
 * The code generator of x86_64.
 */
const struct cg_target_ops x64_cg_target_ops = {
	&zc_target_x86_64,
	2,
	x64_classes,
	x64_lower_function,
	x64_operand_info,
	x64_successors,
	x64_spill_code,
	x64_finish_frame,
	x64_emit_body,
	x64_register_name,
	NULL,
	x64_address_code
};

/*
 * What the common call lowering needs of one call site, whether it came from
 * an IR call or from the runtime call of a large block copy: the callee, the
 * evaluated arguments, and where the result goes.
 */
struct x64_call_request {
	struct cg_operand callee;		/* a symbol or a register operand */
	int pass_al;				/* tell a variadic callee how many XMM registers are used */
	int ms_abi;				/* the callee is entered by the Microsoft x64 convention */
	unsigned fixed_count;			/* Microsoft convention: arguments from here on are repeated in the integer register when floating point */
	unsigned arg_count;
	const enum ir_type *types;
	const enum ir_ext *exts;
	const struct ir_agg *const *aggs;
	const struct cg_operand *values;	/* scalars: a register or an immediate; long double and aggregates: the memory they are in */
	enum ir_type ret_type;
	const struct ir_agg *ret_agg;
	cg_reg result;				/* scalar result register, or CG_REG_NONE */
	int32_t result_slot;			/* long double result slot, or -1 when the value is dropped */
	struct cg_operand result_memory;	/* aggregate result: the memory the callee's result is stored in, or CG_OPD_NONE */
};

static void x64_count_uses(struct x64_isel *isel);
static void x64_map_registers(struct x64_isel *isel);
static void x64_lower_entry(struct x64_isel *isel);
static void x64_lower_entry_ms(struct x64_isel *isel);
static void x64_lower_block(struct x64_isel *isel, const struct ir_block *block);
static void x64_lower_inst(struct x64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static struct cg_operand x64_value(struct x64_isel *isel, const struct ir_operand *operand, enum ir_type type);
static struct cg_operand x64_address(struct x64_isel *isel, const struct ir_operand *base, int64_t offset, unsigned size);
static void x64_lower_global_address(struct x64_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
static int x64_symbol_is_local(const struct ir_module *module, uint32_t symbol);
static void x64_lower_binary(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_division(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_shift(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_icmp(struct x64_isel *isel, const struct ir_inst *inst, const struct ir_inst *branch);
static void x64_lower_int_conversion(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_load(struct x64_isel *isel, const struct ir_inst *inst);
static int x64_load_extend_fused(const struct x64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static void x64_lower_load_extend(struct x64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static void x64_lower_store(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_memcpy(struct x64_isel *isel, const struct ir_operand *dst, const struct ir_operand *src, uint64_t size, unsigned align);
static void x64_lower_memset(struct x64_isel *isel, const struct ir_operand *dst, const struct ir_operand *byte, uint64_t size, unsigned align);
static void x64_lower_alloca(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_call(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_return(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_branch(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_switch(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_vastart(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_vaarg(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_load_pieces(struct x64_isel *isel, cg_reg dst, const struct cg_operand *address, unsigned size);
static void x64_store_pieces(struct x64_isel *isel, const struct cg_operand *address, cg_reg src, unsigned size);
static void x64_move_constant(struct x64_isel *isel, cg_reg dst, uint64_t value, unsigned size);
static void x64_init_call_tables(void);
static void x64_lower_stacksave(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_stackrestore(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_tls_address(struct x64_isel *isel, cg_reg result, uint32_t symbol, int64_t offset);
static void x64_lower_atomic_load(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_atomic_store(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_atomic_rmw(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_cmpxchg(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_fence(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_asm(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_add_offset(struct x64_isel *isel, cg_reg address, int64_t offset);

/* The helpers of this file that the design does not name. */
static void x64_note_use(unsigned *use_count, const struct ir_operand *operand);
static int x64_foldable_address(const struct x64_isel *isel, const struct ir_inst *inst);
static int x64_has_redef(const struct ir_block *block, uint32_t start_pos, uint32_t end_pos, ir_vreg vreg);
static int x64_match_scaled_index(const struct x64_isel *isel, const unsigned *definition_count, const struct ir_inst *const *definition, const uint32_t *definition_block, const uint32_t *definition_pos, uint32_t def_block, uint32_t add_pos, ir_vreg x_vreg, ir_vreg *index_out, unsigned *scale_out, uint32_t *shift_pos_out);
static void x64_find_mem_forms(struct x64_isel *isel, const unsigned *definition_count, const struct ir_inst *const *definition, const uint32_t *definition_block, const uint32_t *definition_pos);
static int x64_inst_uses_vreg(const struct ir_inst *inst, ir_vreg vreg);
static int x64_is_fold_barrier(const struct ir_inst *inst);
static int x64_can_fold_load_into(const struct ir_inst *load_inst, const struct ir_inst *use_inst);
static void x64_find_folded_loads(struct x64_isel *isel, const unsigned *definition_count);
static int x64_slot_overaligned(const struct x64_isel *isel, uint32_t ir_slot);
static struct cg_operand x64_slot_object(struct x64_isel *isel, uint32_t ir_slot);
static struct cg_operand x64_force_register(struct x64_isel *isel, struct cg_operand operand);
static struct cg_operand x64_force_encodable(struct x64_isel *isel, struct cg_operand operand);
static void x64_two_address(struct x64_isel *isel, uint32_t opcode, cg_reg result, unsigned size, struct cg_operand first, struct cg_operand second);
static struct cg_operand x64_call_target(struct x64_isel *isel, uint32_t symbol);
static int64_t x64_sign_extend(uint64_t value, unsigned size);
static int x64_immediate_fits(int64_t value, unsigned size);
static cg_reg x64_new_register(struct x64_isel *isel, unsigned reg_class);
static struct cg_inst *x64_append(struct x64_isel *isel, uint32_t opcode, unsigned operand_count);
static void x64_emit1(struct x64_isel *isel, uint32_t opcode, struct cg_operand first);
static void x64_emit2(struct x64_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
static void x64_emit3(struct x64_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third);
static uint32_t x64_new_block(struct x64_isel *isel);
static uint32_t x64_ir_block(const struct x64_isel *isel, uint32_t block);
static struct cg_operand x64_register_value(struct x64_isel *isel, const struct ir_operand *operand, enum ir_type type);
static struct cg_operand x64_encodable_value(struct x64_isel *isel, const struct ir_operand *operand, enum ir_type type);
static struct cg_operand x64_memory_at(const struct cg_operand *memory, int64_t extra, unsigned size);
static cg_reg x64_memory_address(struct x64_isel *isel, const struct cg_operand *memory);
static void x64_copy_memory(struct x64_isel *isel, const struct cg_operand *dst, const struct cg_operand *src, uint64_t size);
static void x64_fill_memory(struct x64_isel *isel, const struct cg_operand *dst, cg_reg pattern, uint64_t size);
static void x64_copy_value(struct x64_isel *isel, enum ir_type type, cg_reg dst, const struct cg_operand *source);
static int x64_branch_fused(const struct x64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
static void x64_lower_multiply(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_mulh(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_unary(struct x64_isel *isel, const struct ir_inst *inst);
static cg_reg x64_asm_fixed_register(char letter);
static cg_reg x64_asm_clobber_register(const char *name);
static cg_reg x64_asm_first_free(const cg_reg *table, uint64_t avoid);
static int x64_asm_list_has(const cg_reg *list, cg_reg reg);
static void x64_asm_add(cg_reg *list, cg_reg reg);
static int x64_asm_high_byte_of(const char *text, unsigned number);
static int x64_asm_needs_high(const struct ir_asm *description, unsigned number);
static int x64_asm_choose_registers(struct x64_isel *isel, const struct ir_inst *inst, cg_reg *place);
static cg_reg x64_widen_to_32(struct x64_isel *isel, const struct ir_operand *operand, enum ir_type type, int is_signed);
static void x64_lower_constant(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_copy(struct x64_isel *isel, const struct ir_inst *inst);
static void x64_lower_runtime_call(struct x64_isel *isel, const char *name, const struct cg_operand *first, const struct cg_operand *second, const struct cg_operand *third);
static void x64_emit_call(struct x64_isel *isel, const struct x64_call_request *request);
static cg_reg x64_copy_address(struct x64_isel *isel, uint32_t slot, unsigned align);
static void x64_store_stack_argument(struct x64_isel *isel, const struct x64_call_request *request, unsigned number, const struct x64_arg_loc *loc);
static void x64_place_register_argument(struct x64_isel *isel, const struct x64_call_request *request, unsigned number, const struct x64_arg_loc *loc);
static void x64_take_call_result(struct x64_isel *isel, const struct x64_call_request *request, const struct x64_call_layout *layout);
static uint32_t x64_return_mask(const struct x64_arg_loc *loc);
static void x64_load_part(struct x64_isel *isel, cg_reg dst, const struct x64_part *part, const struct cg_operand *object);
static void x64_store_part(struct x64_isel *isel, const struct cg_operand *object, const struct x64_part *part, cg_reg src);
static void x64_lower_switch_table(struct x64_isel *isel, const struct ir_inst *inst, cg_reg value);
static void x64_lower_switch_chain(struct x64_isel *isel, const struct ir_inst *inst, cg_reg value);
static void x64_lower_va_overflow(struct x64_isel *isel, const struct ir_inst *inst, cg_reg list, uint32_t merge_block);
static void x64_lower_va_registers(struct x64_isel *isel, const struct ir_inst *inst, cg_reg list, const struct x64_classification *classification, uint32_t merge_block);
static uint64_t x64_named_stack_end(const struct x64_isel *isel);

/*
 * Lowers one IR function into MIR with virtual registers: the calling convention, then each instruction: 0, or -1 after a diagnostic.
 */
int
x64_lower_function(
	struct cg_func *out,
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_diag *diag)
{
	struct x64_isel isel;
	struct cg_width_rules width_rules;
	unsigned long errors_before;
	uint32_t block_count;
	uint32_t block_number;

	/* Fills the implicit-use tables that the descriptions of calls and returns read. */
	x64_init_call_tables();

	/* Starts the state of this function with the output, the module and no maps yet. */
	memset(&isel, 0, sizeof(isel));
	isel.out = out;
	isel.module = module;
	isel.func = func;
	isel.diag = diag;
	isel.arena = out->arena;
	isel.hidden_return = CG_REG_NONE;
	isel.save_area_slot = -1;
	if (func->call_conv == IR_CC_MS_X64)
		out->target_flags |= X64_FUNC_MS_ABI;
	if ((module->features & ZC_FEAT_GENERAL_REGS_ONLY) != 0)
		out->target_flags |= X64_FUNC_GENERAL_REGS_ONLY;

	errors_before = diag->error_count;

	/* Counts the uses of each register, then gives every register and slot its machine form. */
	x64_count_uses(&isel);
	x64_map_registers(&isel);

	/* Computes bit widths when drop-extend is active. */
	if ((func->passes & IR_PASS_DROP_EXTEND) != 0) {
		width_rules.load_bits_8 = 8;
		width_rules.load_bits_16 = 16;
		width_rules.load_bits_32 = 32;
		width_rules.narrow_bits = 32;
		width_rules.subword_bits = 64;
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
	x64_lower_entry(&isel);

	/* Lowers each IR block into its machine block. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		x64_lower_block(&isel, ir_block_at(func, block_number));

	free(isel.vreg_widths);
	isel.vreg_widths = NULL;

	/* Reports a function that had a form this lowering cannot do. */
	if (diag->error_count != errors_before)
		return -1;

	/* Succeeded: the function is in machine form with virtual registers. */
	return 0;
}

/*
 * Reports the uses, definitions, ties, fixed registers, clobbers and terminator, call and copy flags of one MIR instruction.
 */
void
x64_operand_info(
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	unsigned position;
	uint64_t packed;
	unsigned general_count;
	unsigned sse_count;
	unsigned passes_al;
	unsigned mask;

	/* Fills the implicit-use tables first, so that a call described before any lowering is complete. */
	x64_init_call_tables();

	/* Starts from an instruction that reads nothing, writes nothing and fixes nothing. */
	memset(info, 0, sizeof(*info));
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++)
		info->tied[position] = -1;

	/* Describes the instruction by its opcode. */
	switch (inst->opcode) {
	case X64_MOV:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;

		/* Only the full-width register move may be dropped when both sides share a register: a 32-bit move clears the upper half. */
		if (inst->op[0].kind == CG_OPD_REG &&
		    inst->op[1].kind == CG_OPD_REG &&
		    inst->op[0].size == 8 &&
		    inst->op[1].size == 8)
			info->is_copy = 1;
		break;

	case X64_MOVSS:
	case X64_MOVSD:
	case X64_MOVAPS:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;

		/* A scalar is the low part of the register, so a move between two registers is a copy. */
		if (inst->op[0].kind == CG_OPD_REG && inst->op[1].kind == CG_OPD_REG)
			info->is_copy = 1;
		break;

	case X64_MOVABS:
	case X64_ZERO:
	case X64_LEA:
	case X64_SETCC:
	case X64_POP:
	case X64_ALLOCA_ADDR:
	case X64_XMM_ZERO:
	case X64_FS_BASE:
		info->flags[0] = CG_DEF;
		break;

	case X64_MOVSX:
	case X64_MOVZX:
	case X64_ZEXT32:
	case X64_IMUL3:
	case X64_MOVQ_TO_GPR:
	case X64_MOVQ_TO_XMM:
	case X64_CVTSI2SS:
	case X64_CVTSI2SD:
	case X64_CVTTSS2SI:
	case X64_CVTTSD2SI:
	case X64_CVTSS2SD:
	case X64_CVTSD2SS:
		info->flags[0] = CG_DEF;
		info->flags[1] = CG_USE;
		break;

	case X64_ADD:
	case X64_SUB:
	case X64_AND:
	case X64_OR:
	case X64_XOR:
	case X64_IMUL2:
	case X64_ADDSS:
	case X64_ADDSD:
	case X64_SUBSS:
	case X64_SUBSD:
	case X64_MULSS:
	case X64_MULSD:
	case X64_DIVSS:
	case X64_DIVSD:
		info->flags[0] = CG_USE | CG_DEF;
		info->flags[1] = CG_USE;
		break;

	case X64_CMP:
	case X64_TEST:
	case X64_UCOMISS:
	case X64_UCOMISD:
		info->flags[0] = CG_USE;
		info->flags[1] = CG_USE;
		break;

	case X64_NEG:
	case X64_NOT:
		info->flags[0] = CG_USE | CG_DEF;
		break;

	case X64_SHL:
	case X64_SHR:
	case X64_SAR:
		info->flags[0] = CG_USE | CG_DEF;
		info->flags[1] = CG_USE;

		/* A count in a register must be in cl. */
		if (inst->op[1].kind == CG_OPD_REG)
			info->fixed[1] = X64_RCX;
		break;

	case X64_CQTO:
	case X64_CLTD:
		/* The sign of rax fills rdx. */
		info->flags[0] = CG_DEF;
		info->fixed[0] = X64_RDX;
		info->flags[1] = CG_USE;
		info->fixed[1] = X64_RAX;
		break;

	case X64_IDIV:
	case X64_DIV:
		/* The dividend is rdx:rax; the quotient goes to rax and the remainder to rdx. */
		info->flags[0] = CG_USE | CG_DEF;
		info->fixed[0] = X64_RAX;
		info->flags[1] = CG_USE | CG_DEF;
		info->fixed[1] = X64_RDX;
		info->flags[2] = CG_USE;
		break;

	case X64_MUL1:
	case X64_IMUL1:
		/* Multiplies rax by op[2] into rdx:rax; rdx receives the upper 64 bits. */
		info->flags[0] = CG_USE | CG_DEF;
		info->fixed[0] = X64_RAX;
		info->flags[1] = CG_DEF;
		info->fixed[1] = X64_RDX;
		info->flags[2] = CG_USE;
		break;

	case X64_JCC:
	case X64_JMP:
	case X64_JT_TARGET:
		info->is_terminator = 1;
		break;

	case X64_JMP_TABLE:
		/* The index is read; it is dead afterwards, so the jump may use its register. */
		info->flags[0] = CG_USE;
		info->is_terminator = 1;
		break;

	case X64_RET:
		/* The result registers named by the mask are read by the return. */
		mask = (unsigned)inst->op[0].u.imm & 15U;
		info->implicit_uses = x64_return_uses[mask];
		info->is_terminator = 1;
		break;

	case X64_CALL:
		/* The packed operand says which argument registers the call reads. */
		info->flags[0] = CG_USE;
		packed = (uint64_t)inst->op[1].u.imm;
		general_count = (unsigned)(packed & 15U);
		sse_count = (unsigned)((packed >> 4) & 15U);
		passes_al = (unsigned)((packed >> 8) & 1U);
		if (((packed >> X64_CALL_MS_BIT) & 1U) != 0) {
			/* The Microsoft convention packs a mask of slots for each kind of register. */
			info->clobbers = x64_call_clobbers;
			info->implicit_uses = x64_call_uses_ms[packed & 15U][(packed >> 4) & 15U];
			info->implicit_defs = x64_call_results;
			info->is_call = 1;
			break;
		}

		if (general_count > 6)
			zc_internal_error(__FILE__, __LINE__, "call with more than six general registers");
		if (sse_count > 8)
			zc_internal_error(__FILE__, __LINE__, "call with more than eight XMM registers");
		info->clobbers = x64_call_clobbers;
		info->implicit_uses = x64_call_uses[general_count][sse_count][passes_al];
		info->implicit_defs = x64_call_results;
		info->is_call = 1;
		break;

	case X64_PUSH:
		info->flags[0] = CG_USE;
		break;

	case X64_FLD:
	case X64_FSTP:
	case X64_FILD:
	case X64_FISTP:
	case X64_FARITH:
	case X64_FCHS:
	case X64_FUCOMIP:
	case X64_FPOP:
	case X64_FNSTCW:
	case X64_FLDCW:
	case X64_MFENCE:
	case X64_UD2:
		/* The x87 stack and memory are touched, but no register is named. */
		break;

	case X64_XCHG:
	case X64_LOCK_XADD:
		info->flags[0] = CG_USE | CG_DEF;
		break;

	case X64_LOCK_CMPXCHG:
		/* The expected value is in rax and the old value comes back there. */
		info->flags[0] = CG_USE | CG_DEF;
		info->fixed[0] = X64_RAX;
		info->flags[1] = CG_USE;
		break;

	case X64_LOCK_ADD:
	case X64_LOCK_AND:
	case X64_LOCK_OR:
	case X64_LOCK_XOR:
		info->flags[1] = CG_USE;
		break;

	case X64_ASM:
		/* An inline assembly statement reads, writes and destroys the registers its description lists, as a call does. */
		if (inst->inline_asm == NULL)
			zc_internal_error(__FILE__, __LINE__, "asm instruction without its description");

		info->implicit_uses = inst->inline_asm->uses;
		info->implicit_defs = inst->inline_asm->defs;
		info->clobbers = inst->inline_asm->clobbers;
		break;

	case X64_TLS_GD:
		/* The general-dynamic sequence calls the thread-local address function. */
		info->clobbers = x64_call_clobbers;
		info->implicit_defs = x64_call_results;
		info->is_call = 1;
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
x64_successors(
	const struct cg_inst *terminator,
	struct zc_vec *succs)
{
	uint32_t *slot;

	/* A conditional jump reaches its target; the jump after it reaches the other. */
	if (terminator->opcode == X64_JCC) {
		slot = zc_vec_push(succs);
		*slot = terminator->op[1].u.block;
		return;
	}

	/* A jump and a jump-table entry reach their target. */
	if (terminator->opcode == X64_JMP || terminator->opcode == X64_JT_TARGET) {
		slot = zc_vec_push(succs);
		*slot = terminator->op[0].u.block;
		return;
	}

	/* The jump that reads the table index and the return reach nothing themselves: the entries after the jump name the targets. */
	if (terminator->opcode == X64_JMP_TABLE || terminator->opcode == X64_RET)
		return;

	/* Any other instruction is not a terminator. */
	zc_internal_error(__FILE__, __LINE__, "successors of an instruction that is not a terminator");
}

/* Adds one operand's register to the use counts. */
static void
x64_note_use(
	unsigned *use_count,
	const struct ir_operand *operand)
{
	/* Only a register operand is a use of a register. */
	if (operand->kind == IR_OPD_VREG)
		use_count[operand->u.vreg]++;
}

/* Returns whether an IR slot is aligned to more than the frame keeps, so its address is rounded up where it is used. */
static int
x64_slot_overaligned(
	const struct x64_isel *isel,
	uint32_t ir_slot)
{
	const struct ir_slot *slot;

	/* A slot that has no place in the frame has no address to round. */
	slot = ir_slot_at(isel->func, ir_slot);
	if (slot->size == 0)
		return 0;

	/* Succeeded: whether the alignment is more than the frame keeps. */
	return slot->align > X64_SLOT_ALIGN;
}

/*
 * Returns the memory of an IR slot, through its address rounded up to its alignment when it is over-aligned.
 *
 * Such a slot has the alignment less 16 bytes more than its size, and its start is a multiple of 16, so the
 * rounded address plus the size stays inside the slot.
 */
static struct cg_operand
x64_slot_object(
	struct x64_isel *isel,
	uint32_t ir_slot)
{
	const struct ir_slot *slot;
	cg_reg address;

	/* A slot the frame aligns well enough is a constant offset from rbp. */
	if (!x64_slot_overaligned(isel, ir_slot))
		return cg_opd_slot((uint32_t)isel->slot_map[ir_slot], 0, 8);

	/* The start of the slot, rounded up to the alignment. */
	slot = ir_slot_at(isel->func, ir_slot);
	address = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_LEA, cg_opd_reg(address, 8), cg_opd_slot((uint32_t)isel->slot_map[ir_slot], 0, 8));
	x64_emit2(isel, X64_ADD, cg_opd_reg(address, 8), cg_opd_imm((int64_t)slot->align - 1, 8));
	x64_emit2(isel, X64_AND, cg_opd_reg(address, 8), cg_opd_imm(-(int64_t)slot->align, 8));

	/* Succeeded: the memory at the rounded address. */
	return cg_opd_mem(address, CG_REG_NONE, 1, 0, 8);
}

/* Tells whether a definition can be folded into the address of the one load or store that uses it. */
static int
x64_foldable_address(
	const struct x64_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_symbol *symbol;
	int local;

	/* The address of a slot is a constant offset from the frame, unless the slot's address has to be rounded up. */
	if (inst->op == IR_SLOTADDR)
		return !x64_slot_overaligned(isel, inst->slot);

	/* Anything else must be the address of a defined, bound symbol that is not thread-local. */
	if (inst->op != IR_GLOBALADDR)
		return 0;

	if (inst->a[0].kind != IR_OPD_GLOBAL)
		return 0;

	symbol = ir_symbol_at(isel->module, inst->a[0].u.global.symbol);
	if (symbol->thread_local)
		return 0;

	local = x64_symbol_is_local(isel->module, inst->a[0].u.global.symbol);
	if (!local)
		return 0;

	/* Succeeded: the address is a PC-relative reference. */
	return 1;
}

/* Counts the uses of every IR register of the function and finds the addresses that fold into a load or store. */
static void
x64_count_uses(
	struct x64_isel *isel)
{
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_param *param;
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
	if (total_insts != 0) {
		isel->mem_form = zc_arena_alloc(isel->arena, total_insts * sizeof(struct x64_mem_form), sizeof(int64_t));
		isel->folded_inst = zc_arena_alloc(isel->arena, total_insts * sizeof(unsigned char), sizeof(unsigned char));
		isel->folded_load = zc_arena_alloc(isel->arena, total_insts * sizeof(const struct ir_inst *), sizeof(const struct ir_inst *));
		isel->folded_load_id = zc_arena_alloc(isel->arena, total_insts * sizeof(uint32_t), sizeof(uint32_t));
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
				x64_note_use(isel->use_count, &inst->a[operand_number]);

			/* A call also reads its callee, its arguments and the address its result goes to. */
			if (inst->op == IR_CALL) {
				x64_note_use(isel->use_count, &inst->call->callee);
				x64_note_use(isel->use_count, &inst->call->ret_address);
				for (number = 0;
				     number < inst->call->arg_count;
				     number++)
					x64_note_use(isel->use_count, &inst->call->args[number].value);
			}

			/* An inline assembly statement reads every operand it has. */
			if (inst->op == IR_ASM && inst->inline_asm != NULL) {
				for (number = 0;
				     number < inst->inline_asm->operand_count;
				     number++)
					x64_note_use(isel->use_count, &inst->inline_asm->operands[number].value);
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

			foldable = x64_foldable_address(isel, definition[address]);
			if (foldable)
				isel->folded_address[address] = definition[address];
		}
	}

	/* Recognizes base + index * scale + disp addressing forms when the address pass is active. */
	if ((func->passes & IR_PASS_ADDRESS) != 0)
		x64_find_mem_forms(isel, definition_count, definition, definition_block, definition_pos);

	/* Folds single-use loads into subsequent arithmetic and comparisons when fold-load is active. */
	if ((func->passes & IR_PASS_FOLD_LOAD) != 0)
		x64_find_folded_loads(isel, definition_count);
}

/* Tells whether any instruction in block from start_pos up to (not including) end_pos defines vreg. */
static int
x64_has_redef(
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

/* Matches x_vreg as a single-use I64 shift by 1..3 or multiply by 2, 4, 8 before add_pos with no intervening redefinition of index. */
static int
x64_match_scaled_index(
	const struct x64_isel *isel,
	const unsigned *definition_count,
	const struct ir_inst *const *definition,
	const uint32_t *definition_block,
	const uint32_t *definition_pos,
	uint32_t def_block,
	uint32_t add_pos,
	ir_vreg x_vreg,
	ir_vreg *index_out,
	unsigned *scale_out,
	uint32_t *shift_pos_out)
{
	const struct ir_block *block;
	const struct ir_inst *shift_inst;
	ir_vreg idx;
	unsigned scale;
	uint32_t shift_pos;
	uint64_t imm;
	int redef;

	if (definition_count[x_vreg] != 1 || isel->use_count[x_vreg] != 1)
		return 0;

	if (definition_block[x_vreg] != def_block)
		return 0;

	shift_pos = definition_pos[x_vreg];
	if (shift_pos >= add_pos)
		return 0;

	shift_inst = definition[x_vreg];
	if (shift_inst == NULL || shift_inst->type != IR_I64)
		return 0;

	idx = 0;
	scale = 0;
	if (shift_inst->op == IR_SHL &&
	    shift_inst->a[0].kind == IR_OPD_VREG &&
	    shift_inst->a[1].kind == IR_OPD_IMM) {
		imm = shift_inst->a[1].u.imm;
		if (imm == 1 || imm == 2 || imm == 3) {
			idx = shift_inst->a[0].u.vreg;
			scale = (unsigned)(1U << imm);
		}
	} else if (shift_inst->op == IR_MUL) {
		if (shift_inst->a[0].kind == IR_OPD_VREG && shift_inst->a[1].kind == IR_OPD_IMM) {
			imm = shift_inst->a[1].u.imm;
			if (imm == 2 || imm == 4 || imm == 8) {
				idx = shift_inst->a[0].u.vreg;
				scale = (unsigned)imm;
			}
		} else if (shift_inst->a[1].kind == IR_OPD_VREG && shift_inst->a[0].kind == IR_OPD_IMM) {
			imm = shift_inst->a[0].u.imm;
			if (imm == 2 || imm == 4 || imm == 8) {
				idx = shift_inst->a[1].u.vreg;
				scale = (unsigned)imm;
			}
		}
	}

	if (scale == 0 || idx == 0 || idx == x_vreg)
		return 0;

	/* Rejects when the index register is overwritten between the shift and the add. */
	block = ir_block_at(isel->func, def_block);
	redef = x64_has_redef(block, shift_pos + 1, add_pos, idx);
	if (redef)
		return 0;

	*index_out = idx;
	*scale_out = scale;
	*shift_pos_out = shift_pos;

	/* Succeeded: x_vreg scales index_out by scale_out. */
	return 1;
}

/* Finds foldable base + index * scale + disp addressing forms within each block and updates use counts. */
static void
x64_find_mem_forms(
	struct x64_isel *isel,
	const unsigned *definition_count,
	const struct ir_inst *const *definition,
	const uint32_t *definition_block,
	const uint32_t *definition_pos)
{
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *def_inst;
	const struct ir_inst *use_inst;
	ir_vreg addr_vreg;
	ir_vreg cand_b;
	ir_vreg cand_x;
	ir_vreg base;
	ir_vreg idx;
	unsigned scale;
	unsigned valid_uses;
	uint32_t def_block;
	uint32_t def_pos;
	uint32_t def_id;
	uint32_t shift_pos;
	uint32_t shift_id;
	uint32_t last_use_pos;
	uint32_t pos;
	uint32_t inst_count;
	uint32_t use_id;
	int has_shift;
	int matched;
	int redef_base;
	int redef_idx;

	func = isel->func;

	/* Checks each single-definition 64-bit add whose uses are all scalar load/store addresses in the same block. */
	for (addr_vreg = 1;
	     addr_vreg <= func->vreg_count;
	     addr_vreg++) {
		if (definition_count[addr_vreg] != 1 || isel->use_count[addr_vreg] == 0)
			continue;

		def_inst = definition[addr_vreg];
		if (def_inst == NULL || def_inst->op != IR_ADD || def_inst->type != IR_I64)
			continue;

		if (def_inst->a[0].kind != IR_OPD_VREG || def_inst->a[1].kind != IR_OPD_VREG)
			continue;

		def_block = definition_block[addr_vreg];
		def_pos = definition_pos[addr_vreg];
		block = ir_block_at(func, def_block);
		inst_count = ir_inst_count(block);

		/* Verifies every use of addr_vreg in the function is an eligible load/store address after def_pos in this block. */
		valid_uses = 0;
		last_use_pos = def_pos;
		for (pos = def_pos + 1;
		     pos < inst_count;
		     pos++) {
			use_inst = ir_inst_at(block, pos);
			if (use_inst->op != IR_LOAD && use_inst->op != IR_STORE)
				continue;

			if (use_inst->type == IR_F80 || use_inst->type == IR_F128)
				continue;

			if (use_inst->a[0].kind != IR_OPD_VREG || use_inst->a[0].u.vreg != addr_vreg)
				continue;

			if (use_inst->op == IR_STORE &&
			    use_inst->a[1].kind == IR_OPD_VREG &&
			    use_inst->a[1].u.vreg == addr_vreg)
				continue;

			if (!x64_immediate_fits(use_inst->offset, 8))
				continue;

			valid_uses++;
			last_use_pos = pos;
		}

		if (valid_uses == 0 || valid_uses != isel->use_count[addr_vreg])
			continue;

		cand_b = def_inst->a[0].u.vreg;
		cand_x = def_inst->a[1].u.vreg;
		base = 0;
		idx = 0;
		scale = 0;
		shift_pos = 0;
		has_shift = 0;

		/* Tries folding a shift or multiply on the right operand, then on the left operand. */
		matched = x64_match_scaled_index(isel, definition_count, definition, definition_block, definition_pos, def_block, def_pos, cand_x, &idx, &scale, &shift_pos);
		if (matched && cand_b != addr_vreg && idx != addr_vreg) {
			redef_base = x64_has_redef(block, def_pos + 1, last_use_pos, cand_b);
			redef_idx = x64_has_redef(block, def_pos + 1, last_use_pos, idx);
			if (!redef_base && !redef_idx) {
				base = cand_b;
				has_shift = 1;
			}
		}

		if (scale == 0) {
			matched = x64_match_scaled_index(isel, definition_count, definition, definition_block, definition_pos, def_block, def_pos, cand_b, &idx, &scale, &shift_pos);
			if (matched && cand_x != addr_vreg && idx != addr_vreg) {
				redef_base = x64_has_redef(block, def_pos + 1, last_use_pos, cand_x);
				redef_idx = x64_has_redef(block, def_pos + 1, last_use_pos, idx);
				if (!redef_base && !redef_idx) {
					base = cand_x;
					has_shift = 1;
				} else {
					scale = 0;
				}
			} else {
				scale = 0;
			}
		}

		/* Falls back to unscaled (base, index, 1) when no shift/multiply can be folded. */
		if (scale == 0) {
			if (cand_b == addr_vreg || cand_x == addr_vreg)
				continue;

			redef_base = x64_has_redef(block, def_pos + 1, last_use_pos, cand_b);
			redef_idx = x64_has_redef(block, def_pos + 1, last_use_pos, cand_x);
			if (redef_base || redef_idx)
				continue;

			base = cand_b;
			idx = cand_x;
			scale = 1;
		}

		/* Marks the folded add (and optional shift) and updates register use counts. */
		def_id = isel->block_inst_base[def_block] + def_pos;
		isel->folded_inst[def_id] = 1;
		isel->use_count[cand_b]--;
		isel->use_count[cand_x]--;

		if (has_shift) {
			shift_id = isel->block_inst_base[def_block] + shift_pos;
			isel->folded_inst[shift_id] = 1;
			isel->use_count[idx]--;
		}

		/* Attaches the memory form to each load/store use and accounts for its base and index reads. */
		for (pos = def_pos + 1;
		     pos <= last_use_pos;
		     pos++) {
			use_inst = ir_inst_at(block, pos);
			if (use_inst->op != IR_LOAD && use_inst->op != IR_STORE)
				continue;

			if (use_inst->a[0].kind != IR_OPD_VREG || use_inst->a[0].u.vreg != addr_vreg)
				continue;

			use_id = isel->block_inst_base[def_block] + pos;
			isel->mem_form[use_id].base = base;
			isel->mem_form[use_id].index = idx;
			isel->mem_form[use_id].scale = scale;
			isel->mem_form[use_id].disp = use_inst->offset;
			isel->use_count[addr_vreg]--;
			isel->use_count[base]++;
			isel->use_count[idx]++;
		}
	}
}

/* Tells whether inst reads vreg in any operand, call argument, or asm input. */
static int
x64_inst_uses_vreg(
	const struct ir_inst *inst,
	ir_vreg vreg)
{
	unsigned index;

	for (index = 0;
	     index < 3;
	     index++) {
		if (inst->a[index].kind == IR_OPD_VREG && inst->a[index].u.vreg == vreg)
			return 1;
	}

	if (inst->op == IR_CALL && inst->call != NULL) {
		if (inst->call->callee.kind == IR_OPD_VREG && inst->call->callee.u.vreg == vreg)
			return 1;

		if (inst->call->ret_address.kind == IR_OPD_VREG && inst->call->ret_address.u.vreg == vreg)
			return 1;

		for (index = 0;
		     index < inst->call->arg_count;
		     index++) {
			if (inst->call->args[index].value.kind == IR_OPD_VREG &&
			    inst->call->args[index].value.u.vreg == vreg)
				return 1;
		}
	}

	if (inst->op == IR_ASM && inst->inline_asm != NULL) {
		for (index = 0;
		     index < inst->inline_asm->operand_count;
		     index++) {
			if (inst->inline_asm->operands[index].value.kind == IR_OPD_VREG &&
			    inst->inline_asm->operands[index].value.u.vreg == vreg)
				return 1;
		}
	}

	return 0;
}

/* Tells whether inst may write memory or act as an ordering barrier across which a load cannot move. */
static int
x64_is_fold_barrier(
	const struct ir_inst *inst)
{
	switch (inst->op) {
	case IR_STORE:
	case IR_CALL:
	case IR_ASM:
	case IR_ATOMIC_LOAD:
	case IR_ATOMIC_STORE:
	case IR_ATOMIC_RMW:
	case IR_CMPXCHG:
	case IR_FENCE:
	case IR_MEMCPY:
	case IR_MEMSET:
	case IR_VASTART:
	case IR_VAARG:
	case IR_VACOPY:
	case IR_STACKRESTORE:
	case IR_ALLOCA:
		return 1;
	default:
		return 0;
	}
}

/* Tells whether load_inst's result can be folded as a memory operand into use_inst. */
static int
x64_can_fold_load_into(
	const struct ir_inst *load_inst,
	const struct ir_inst *use_inst)
{
	ir_vreg value;
	int in_a0;
	int in_a1;

	if (use_inst->type != load_inst->type)
		return 0;

	value = load_inst->result;
	in_a0 = (use_inst->a[0].kind == IR_OPD_VREG && use_inst->a[0].u.vreg == value);
	in_a1 = (use_inst->a[1].kind == IR_OPD_VREG && use_inst->a[1].u.vreg == value);
	if (!in_a0 && !in_a1)
		return 0;

	/* Narrow integer loads fold only into comparisons of the same width. */
	if (load_inst->type == IR_I8 || load_inst->type == IR_I16)
		return use_inst->op == IR_ICMP;

	/* 32-bit and 64-bit integer loads fold into two-address ALU ops, IMUL2, and comparisons. */
	if (load_inst->type == IR_I32 || load_inst->type == IR_I64) {
		switch (use_inst->op) {
		case IR_ADD:
		case IR_AND:
		case IR_OR:
		case IR_XOR:
		case IR_MUL:
		case IR_ICMP:
			return 1;
		case IR_SUB:
			return in_a1 && !in_a0;
		default:
			return 0;
		}
	}

	/* Scalar floating loads fold into SSE binary arithmetic. */
	if (load_inst->type == IR_F32 || load_inst->type == IR_F64) {
		switch (use_inst->op) {
		case IR_FADD:
		case IR_FMUL:
			return 1;
		case IR_FSUB:
		case IR_FDIV:
			return in_a1 && !in_a0;
		default:
			return 0;
		}
	}

	return 0;
}

/* Folds eligible non-volatile single-use loads into their consumer instruction within the same block. */
static void
x64_find_folded_loads(
	struct x64_isel *isel,
	const unsigned *definition_count)
{
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *load_inst;
	const struct ir_inst *mid_inst;
	const struct ir_inst *use_inst;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t load_pos;
	uint32_t pos;
	uint32_t load_id;
	uint32_t mid_id;
	uint32_t use_id;
	ir_vreg val_vreg;
	ir_vreg addr_base;
	ir_vreg addr_index;
	int blocked;
	int uses_val;

	func = isel->func;
	block_count = ir_block_count(func);

	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);

		for (load_pos = 0;
		     load_pos < inst_count;
		     load_pos++) {
			load_inst = ir_inst_at(block, load_pos);
			if (load_inst->op != IR_LOAD)
				continue;

			if ((load_inst->flags & IR_FLAG_VOLATILE) != 0)
				continue;

			if (load_inst->result == 0)
				continue;

			if (load_inst->type == IR_F80 || load_inst->type == IR_F128)
				continue;

			val_vreg = load_inst->result;
			if (definition_count[val_vreg] != 1 || isel->use_count[val_vreg] != 1)
				continue;

			load_id = isel->block_inst_base[block_number] + load_pos;

			/* Identifies any IR registers read by the load's address calculation. */
			addr_base = 0;
			addr_index = 0;
			if (isel->mem_form != NULL && isel->mem_form[load_id].scale != 0) {
				addr_base = isel->mem_form[load_id].base;
				addr_index = isel->mem_form[load_id].index;
			} else if (load_inst->a[0].kind == IR_OPD_VREG &&
				   isel->folded_address[load_inst->a[0].u.vreg] == NULL) {
				addr_base = load_inst->a[0].u.vreg;
			}

			/* Walks forward in the block until the single use or a barrier / address redefinition. */
			use_inst = NULL;
			pos = load_pos + 1;
			blocked = 0;
			for (;
			     pos < inst_count;
			     pos++) {
				mid_id = isel->block_inst_base[block_number] + pos;
				if (isel->folded_inst != NULL && isel->folded_inst[mid_id] != 0)
					continue;

				mid_inst = ir_inst_at(block, pos);
				uses_val = x64_inst_uses_vreg(mid_inst, val_vreg);
				if (!uses_val && isel->mem_form != NULL && isel->mem_form[mid_id].scale != 0) {
					if (isel->mem_form[mid_id].base == val_vreg ||
					    isel->mem_form[mid_id].index == val_vreg)
						uses_val = 1;
				}

				if (uses_val) {
					use_inst = mid_inst;
					break;
				}

				if (x64_is_fold_barrier(mid_inst)) {
					blocked = 1;
					break;
				}

				if (mid_inst->result != 0 &&
				    (mid_inst->result == addr_base || mid_inst->result == addr_index)) {
					blocked = 1;
					break;
				}
			}

			if (blocked || use_inst == NULL)
				continue;

			use_id = isel->block_inst_base[block_number] + pos;
			if (isel->folded_load[use_id] != NULL)
				continue;

			if (!x64_can_fold_load_into(load_inst, use_inst))
				continue;

			/* Two-address lowering writes result before reading the folded memory operand, so result must not alias address regs. */
			if (use_inst->result != 0 &&
			    (use_inst->result == addr_base || use_inst->result == addr_index))
				continue;

			isel->folded_inst[load_id] = 1;
			isel->folded_load[use_id] = load_inst;
			isel->folded_load_id[use_id] = load_id;
			isel->use_count[val_vreg] = 0;
		}
	}
}

/* Gives every IR register a virtual register of its class, or a slot for F80, and every IR slot a machine slot. */
static void
x64_map_registers(
	struct x64_isel *isel)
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
	isel->f80_slot = zc_arena_alloc(isel->arena, register_total * sizeof(int32_t), sizeof(int32_t));
	isel->slot_map = zc_arena_alloc(isel->arena, ((size_t)slot_count + 1) * sizeof(int32_t), sizeof(int32_t));

	/*
	 * Creates the frame slots first and in order, so that IR slot n is machine slot n.  A slot aligned to more than
	 * the frame keeps gets room to round its address up to the alignment.
	 */
	for (slot_number = 0;
	     slot_number < slot_count;
	     slot_number++) {
		ir_slot = ir_slot_at(func, slot_number);
		if (x64_slot_overaligned(isel, slot_number))
			isel->slot_map[slot_number] = (int32_t)cg_slot_new(isel->out, ir_slot->size + ir_slot->align - X64_SLOT_ALIGN, X64_SLOT_ALIGN);
		else
			isel->slot_map[slot_number] = (int32_t)cg_slot_new(isel->out, ir_slot->size, ir_slot->align);

		/* The object's scope decides which other slots may share its bytes. */
		cg_slot_at(isel->out, (uint32_t)isel->slot_map[slot_number])->scope = ir_slot->scope;
	}

	/* The registers fill a by-value aggregate parameter's slot eight bytes at a time, so the slot must be a multiple of eight. */
	for (number = 0;
	     number < func->params.count;
	     number++) {
		param = ir_param_at(func, number);
		if (param->type != IR_BLK)
			continue;

		slot = cg_slot_at(isel->out, (uint32_t)isel->slot_map[param->slot]);
		slot->size = cg_align_up(slot->size, 8);
	}

	/* Gives each register of the function its form. */
	for (register_number = 1;
	     register_number <= func->vreg_count;
	     register_number++) {
		type = ir_vreg_type(func, register_number);
		isel->f80_slot[register_number] = -1;

		switch (type) {
		case IR_I8:
		case IR_I16:
		case IR_I32:
		case IR_I64:
			isel->vreg_map[register_number] = cg_vreg_new(isel->out, X64_CLASS_GPR);
			break;

		case IR_F32:
		case IR_F64:
			isel->vreg_map[register_number] = cg_vreg_new(isel->out, X64_CLASS_XMM);
			break;

		case IR_F80:
			/* A long double never lives in a register: it has 16 bytes of frame. */
			isel->f80_slot[register_number] = (int32_t)cg_slot_new(isel->out, 16, 16);
			break;

		default:
			zc_internal_error(__FILE__, __LINE__, "register of a type x86_64 has no register for");
			break;
		}
	}
}

/* Lowers the entry: parameters from their ABI locations, the variadic save area. */
static void
x64_lower_entry(
	struct x64_isel *isel)
{
	const struct ir_func *func;
	const struct ir_param *param;
	const struct x64_arg_loc *loc;
	struct cg_operand object;
	struct cg_operand source;
	struct cg_operand destination;
	enum ir_type *types;
	const struct ir_agg **aggs;
	unsigned count;
	unsigned number;
	unsigned part_number;
	unsigned size;
	uint32_t slot;

	func = isel->func;
	count = (unsigned)func->params.count;

	/* A function of the Microsoft convention has its own layout and its own copies. */
	if (func->call_conv == IR_CC_MS_X64) {
		x64_lower_entry_ms(isel);
		return;
	}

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

	x64_layout_call(count, types, (const struct ir_agg *const *)aggs, func->ret_type, func->ret_agg, isel->arena, &isel->params);

	/* A result in memory comes with its address in rdi; keep it for the return. */
	if (isel->params.ret.by_hidden_pointer) {
		isel->hidden_return = x64_new_register(isel, X64_CLASS_GPR);
		x64_emit2(isel, X64_MOV, cg_opd_reg(isel->hidden_return, 8), cg_opd_reg(X64_RDI, 8));
	}

	/*
	 * A variadic function saves every argument register in its register save
	 * area without looking at al, so that no branch comes before the copies
	 * of the parameters.
	 */
	if (func->variadic) {
		slot = cg_slot_new(isel->out, X64_SAVE_AREA_SIZE, 16);
		isel->save_area_slot = (int32_t)slot;
		for (number = 0;
		     number < 6;
		     number++)
			x64_emit2(isel, X64_MOV, cg_opd_slot(slot, 8 * (int64_t)number, 8), cg_opd_reg(x64_gp_argument_registers[number], 8));

		for (number = 0;
		     number < 8 && (isel->module->features & ZC_FEAT_GENERAL_REGS_ONLY) == 0;
		     number++)
			x64_emit2(isel, X64_MOVAPS, cg_opd_slot(slot, X64_SAVE_AREA_SSE_OFFSET + 16 * (int64_t)number, 16), cg_opd_reg(x64_sse_argument_registers[number], 16));
	}

	/*
	 * Every parameter that arrives in a register is taken out of it first, in
	 * one pass without calls, since the copy of a large aggregate on the stack
	 * calls memcpy and that destroys the argument registers still to be read.
	 */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		loc = &isel->params.args[number];
		if (loc->on_stack)
			continue;

		if (param->type == IR_BLK) {
			/* An aggregate in registers is rebuilt in its slot, an eightbyte at a time. */
			object = x64_slot_object(isel, param->slot);
			for (part_number = 0;
			     part_number < loc->part_count;
			     part_number++)
				x64_store_part(isel, &object, &loc->parts[part_number], loc->parts[part_number].reg);
		} else {
			/* A scalar in a register is copied to its virtual register. */
			size = ir_type_size(param->type);
			source = cg_opd_reg(loc->parts[0].reg, size);
			x64_copy_value(isel, param->type, isel->vreg_map[param->vreg], &source);
		}
	}

	/* Then every parameter on the caller's stack is copied. */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		loc = &isel->params.args[number];
		if (!loc->on_stack)
			continue;

		/* The caller's stack arguments start at rbp + 16, past the saved rbp and the return address. */
		source = cg_opd_mem(X64_RBP, CG_REG_NONE, 1, 16 + (int64_t)loc->stack_offset, 8);

		if (param->type == IR_BLK) {
			/* An aggregate parameter is rebuilt in its slot. */
			object = x64_slot_object(isel, param->slot);
			x64_copy_memory(isel, &object, &source, param->agg->size);
		} else if (param->type == IR_F80) {
			/* A long double parameter always comes on the stack; it is copied to its slot. */
			destination = cg_opd_slot((uint32_t)isel->f80_slot[param->vreg], 0, 10);
			x64_copy_memory(isel, &destination, &source, 10);
		} else {
			/* A scalar that did not fit in a register is loaded from the stack. */
			size = ir_type_size(param->type);
			source.size = size;
			x64_copy_value(isel, param->type, isel->vreg_map[param->vreg], &source);
		}
	}

	/* Goes on to the first IR block. */
	x64_emit1(isel, X64_JMP, cg_opd_block(isel->block_base));
}

/*
 * Lowers the entry of a function of the Microsoft convention.
 *
 * Every parameter that arrives in a register is taken out of it first, in one pass without calls, since a copy of
 * an aggregate may call memcpy and that destroys the registers still to be read; then the parameters on the
 * stack and the aggregates passed by address are copied.
 */
static void
x64_lower_entry_ms(
	struct x64_isel *isel)
{
	const struct ir_func *func;
	const struct ir_param *param;
	const struct x64_arg_loc *loc;
	struct cg_operand object;
	struct cg_operand source;
	struct cg_operand pointer;
	enum ir_type *types;
	const struct ir_agg **aggs;
	cg_reg *pointers;
	unsigned count;
	unsigned number;
	unsigned size;

	func = isel->func;
	count = (unsigned)func->params.count;

	/* A definition with variable arguments is refused by the front end. */
	if (func->variadic)
		zc_internal_error(__FILE__, __LINE__, "variadic function of the Microsoft convention");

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

	x64_layout_call_ms(count, types, (const struct ir_agg *const *)aggs, count, func->ret_type, func->ret_agg, isel->arena, &isel->params);

	/* A result in memory comes with its address in rcx; keep it for the return. */
	if (isel->params.ret.by_hidden_pointer) {
		isel->hidden_return = x64_new_register(isel, X64_CLASS_GPR);
		x64_emit2(isel, X64_MOV, cg_opd_reg(isel->hidden_return, 8), cg_opd_reg(X64_RCX, 8));
	}

	/* First pass: whatever arrives in a register is moved out of it. */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		loc = &isel->params.args[number];
		if (loc->on_stack)
			continue;

		if (loc->by_reference) {
			/* The address of the caller's copy waits in a virtual register. */
			pointers[number] = x64_new_register(isel, X64_CLASS_GPR);
			x64_emit2(isel, X64_MOV, cg_opd_reg(pointers[number], 8), cg_opd_reg(loc->parts[0].reg, 8));
		} else if (param->type == IR_BLK) {
			/* An aggregate of 1, 2, 4 or 8 bytes is rebuilt in its slot from the register. */
			object = x64_slot_object(isel, param->slot);
			x64_store_part(isel, &object, &loc->parts[0], loc->parts[0].reg);
		} else {
			/* A scalar goes to its virtual register. */
			size = ir_type_size(param->type);
			source = cg_opd_reg(loc->parts[0].reg, size);
			x64_copy_value(isel, param->type, isel->vreg_map[param->vreg], &source);
		}
	}

	/* Second pass: whatever is in memory is copied. */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		loc = &isel->params.args[number];

		/* The caller's stack slots start at rbp + 16, past the saved rbp and the return address. */
		source = cg_opd_mem(X64_RBP, CG_REG_NONE, 1, 16 + (int64_t)loc->stack_offset, 8);

		if (loc->by_reference) {
			/* The aggregate is copied from the caller's copy into the slot of this parameter. */
			if (loc->on_stack) {
				pointers[number] = x64_new_register(isel, X64_CLASS_GPR);
				x64_emit2(isel, X64_MOV, cg_opd_reg(pointers[number], 8), source);
			}

			object = x64_slot_object(isel, param->slot);
			pointer = cg_opd_mem(pointers[number], CG_REG_NONE, 1, 0, 8);
			x64_copy_memory(isel, &object, &pointer, param->agg->size);
		} else if (!loc->on_stack) {
			continue;
		} else if (param->type == IR_BLK) {
			object = x64_slot_object(isel, param->slot);
			x64_copy_memory(isel, &object, &source, param->agg->size);
		} else {
			size = ir_type_size(param->type);
			source.size = size;
			x64_copy_value(isel, param->type, isel->vreg_map[param->vreg], &source);
		}
	}

	/* Goes on to the first IR block. */
	x64_emit1(isel, X64_JMP, cg_opd_block(isel->block_base));
}

/* Lowers one IR block. */
static void
x64_lower_block(
	struct x64_isel *isel,
	const struct ir_block *block)
{
	const struct ir_inst *inst;
	const struct ir_inst *next;
	uint32_t inst_count;
	uint32_t inst_number;
	int fused;

	/* The instructions of this block go to its machine block. */
	isel->current = x64_ir_block(isel, block->index);
	inst_count = ir_inst_count(block);

	/* Lowers the instructions in order; folded instructions emit nothing and fused pairs skip the second instruction. */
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

		x64_lower_inst(isel, inst, next);

		fused = x64_branch_fused(isel, inst, next);
		if (!fused)
			fused = x64_load_extend_fused(isel, inst, next);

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
x64_lower_inst(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	const struct ir_inst *branch;
	const struct ir_slot *ir_slot;
	struct cg_operand destination;
	struct cg_operand source;
	cg_reg result;
	int fused;

	/* Lowers the instruction by its operation. */
	switch (inst->op) {
	case IR_COPY:
		x64_lower_copy(isel, inst);
		break;

	case IR_CONST:
		if (ir_type_is_float(inst->type))
			x64_fp_lower(isel, inst, next);
		else
			x64_lower_constant(isel, inst);
		break;

	case IR_SLOTADDR:
		/* An address folded into its load or store makes no instruction; that of an over-aligned slot is rounded up. */
		if (isel->folded_address[inst->result] == NULL) {
			result = isel->vreg_map[inst->result];
			x64_emit2(isel, X64_LEA, cg_opd_reg(result, 8), cg_opd_slot((uint32_t)isel->slot_map[inst->slot], 0, 8));
			if (x64_slot_overaligned(isel, inst->slot)) {
				ir_slot = ir_slot_at(isel->func, inst->slot);
				x64_emit2(isel, X64_ADD, cg_opd_reg(result, 8), cg_opd_imm((int64_t)ir_slot->align - 1, 8));
				x64_emit2(isel, X64_AND, cg_opd_reg(result, 8), cg_opd_imm(-(int64_t)ir_slot->align, 8));
			}
		}
		break;

	case IR_GLOBALADDR:
		if (isel->folded_address[inst->result] == NULL) {
			result = isel->vreg_map[inst->result];
			x64_lower_global_address(isel, result, inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
		}
		break;

	case IR_ADD:
	case IR_SUB:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
		x64_lower_binary(isel, inst);
		break;

	case IR_MUL:
		x64_lower_multiply(isel, inst);
		break;

	case IR_MULHU:
	case IR_MULHS:
		x64_lower_mulh(isel, inst);
		break;

	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
		x64_lower_division(isel, inst);
		break;

	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
		x64_lower_shift(isel, inst);
		break;

	case IR_NEG:
	case IR_NOT:
		x64_lower_unary(isel, inst);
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
		x64_fp_lower(isel, inst, next);
		break;

	case IR_ICMP:
		branch = NULL;
		fused = x64_branch_fused(isel, inst, next);
		if (fused)
			branch = next;
		x64_lower_icmp(isel, inst, branch);
		break;

	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
		x64_lower_int_conversion(isel, inst);
		break;

	case IR_LOAD:
		if (x64_load_extend_fused(isel, inst, next))
			x64_lower_load_extend(isel, inst, next);
		else
			x64_lower_load(isel, inst);
		break;

	case IR_STORE:
		x64_lower_store(isel, inst);
		break;

	case IR_MEMCPY:
		x64_lower_memcpy(isel, &inst->a[0], &inst->a[1], inst->size, inst->align);
		break;

	case IR_MEMSET:
		x64_lower_memset(isel, &inst->a[0], &inst->a[1], inst->size, inst->align);
		break;

	case IR_ALLOCA:
		x64_lower_alloca(isel, inst);
		break;

	case IR_STACKSAVE:
		x64_lower_stacksave(isel, inst);
		break;

	case IR_STACKRESTORE:
		x64_lower_stackrestore(isel, inst);
		break;

	case IR_FRAMEADDR:
		/* rbp is the frame pointer of every function. */
		x64_emit2(isel, X64_MOV, cg_opd_reg(isel->vreg_map[inst->result], 8), cg_opd_reg(X64_RBP, 8));
		break;

	case IR_RETADDR:
		/* The call pushed the return address just above the saved rbp. */
		x64_emit2(isel, X64_MOV, cg_opd_reg(isel->vreg_map[inst->result], 8), cg_opd_mem(X64_RBP, CG_REG_NONE, 1, 8, 8));
		break;

	case IR_ATOMIC_LOAD:
		x64_lower_atomic_load(isel, inst);
		break;

	case IR_ATOMIC_STORE:
		x64_lower_atomic_store(isel, inst);
		break;

	case IR_ATOMIC_RMW:
		x64_lower_atomic_rmw(isel, inst);
		break;

	case IR_CMPXCHG:
		x64_lower_cmpxchg(isel, inst);
		break;

	case IR_FENCE:
		x64_lower_fence(isel, inst);
		break;

	case IR_CALL:
		x64_lower_call(isel, inst);
		break;

	case IR_VASTART:
		x64_lower_vastart(isel, inst);
		break;

	case IR_VAARG:
		x64_lower_vaarg(isel, inst);
		break;

	case IR_VACOPY:
		/* The two va_list objects are plain 24-byte blocks. */
		destination = x64_address(isel, &inst->a[0], 0, 8);
		source = x64_address(isel, &inst->a[1], 0, 8);
		x64_copy_memory(isel, &destination, &source, X64_VA_LIST_SIZE);
		break;

	case IR_VAEND:
		/* The save area needs no release. */
		break;

	case IR_ASM:
		x64_lower_asm(isel, inst);
		break;

	case IR_BR:
	case IR_CBR:
	case IR_UNREACHABLE:
		x64_lower_branch(isel, inst);
		break;

	case IR_SWITCH:
		x64_lower_switch(isel, inst);
		break;

	case IR_RET:
		x64_lower_return(isel, inst);
		break;

	default:
		zc_error(isel->diag, &inst->loc, "%s: x86_64 has no lowering for the operation %s", isel->out->name, ir_op_name(inst->op));
		break;
	}
}

/* Extends the low size bytes of value to a signed 64-bit value. */
static int64_t
x64_sign_extend(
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
 * Tells whether a signed value can be an immediate of an operation of size bytes.
 *
 * Narrow operations take the value as it is in their width; a 64-bit one
 * takes a 32-bit immediate, which the instruction extends to 64 bits.
 */
static int
x64_immediate_fits(
	int64_t value,
	unsigned size)
{
	/* Anything fits in an operation narrower than 64 bits. */
	if (size < 8)
		return 1;

	if (value < -2147483647 - 1)
		return 0;

	if (value > 2147483647)
		return 0;

	/* Succeeded: the value is a sign-extended 32-bit immediate. */
	return 1;
}

/* Returns a new virtual register of a class. */
static cg_reg
x64_new_register(
	struct x64_isel *isel,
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
x64_append(
	struct x64_isel *isel,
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
static void
x64_emit1(
	struct x64_isel *isel,
	uint32_t opcode,
	struct cg_operand first)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operand. */
	inst = x64_append(isel, opcode, 1);
	inst->op[0] = first;
}

/* Appends an instruction of two operands. */
static void
x64_emit2(
	struct x64_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = x64_append(isel, opcode, 2);
	inst->op[0] = first;
	inst->op[1] = second;
}

/* Appends an instruction of three operands. */
static void
x64_emit3(
	struct x64_isel *isel,
	uint32_t opcode,
	struct cg_operand first,
	struct cg_operand second,
	struct cg_operand third)
{
	struct cg_inst *inst;

	/* Appends the instruction and sets its operands. */
	inst = x64_append(isel, opcode, 3);
	inst->op[0] = first;
	inst->op[1] = second;
	inst->op[2] = third;
}

/* Appends an empty machine block and returns its number. */
static uint32_t
x64_new_block(
	struct x64_isel *isel)
{
	struct cg_block *block;

	/* Asks the function for the block. */
	block = cg_block_new(isel->out);

	/* Succeeded: the number of the new block. */
	return block->index;
}

/* Returns the machine block of an IR block. */
static uint32_t
x64_ir_block(
	const struct x64_isel *isel,
	uint32_t block)
{
	/* The entry block comes first, so every IR block moves up by the base. */
	return block + isel->block_base;
}

/* Puts an operand that may be an immediate into a register. */
static struct cg_operand
x64_force_register(
	struct x64_isel *isel,
	struct cg_operand operand)
{
	cg_reg temporary;

	/* A register is already there. */
	if (operand.kind != CG_OPD_IMM)
		return operand;

	/* A constant is moved into a new register of the operand's width. */
	temporary = x64_new_register(isel, X64_CLASS_GPR);
	x64_move_constant(isel, temporary, (uint64_t)operand.u.imm, operand.size);

	/* Succeeded: the register that holds the constant. */
	return cg_opd_reg(temporary, operand.size);
}

/* Keeps an immediate that the operation can encode and puts any other into a register. */
static struct cg_operand
x64_force_encodable(
	struct x64_isel *isel,
	struct cg_operand operand)
{
	int fits;

	/* A register needs nothing. */
	if (operand.kind != CG_OPD_IMM)
		return operand;

	/* An immediate that fits is kept. */
	fits = x64_immediate_fits(operand.u.imm, operand.size);
	if (fits)
		return operand;

	/* Succeeded: the constant, in a register. */
	return x64_force_register(isel, operand);
}

/* Returns an IR value as a register operand, moving a constant into one. */
static struct cg_operand
x64_register_value(
	struct x64_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	struct cg_operand value;

	/* Takes the value and puts a constant into a register. */
	value = x64_value(isel, operand, type);
	value = x64_force_register(isel, value);

	/* Succeeded: a register. */
	return value;
}

/* Returns an IR value as a register or an immediate the instruction can encode. */
static struct cg_operand
x64_encodable_value(
	struct x64_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	struct cg_operand value;

	/* Takes the value and moves a constant that does not fit into a register. */
	value = x64_value(isel, operand, type);
	value = x64_force_encodable(isel, value);

	/* Succeeded: a register or an encodable immediate. */
	return value;
}

/* Returns the MIR operand of an IR value: register or immediate. */
static struct cg_operand
x64_value(
	struct x64_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type)
{
	struct cg_operand value;
	cg_reg reg;
	unsigned size;

	size = ir_type_size(type);

	/* Takes the value by what the operand is. */
	switch (operand->kind) {
	case IR_OPD_VREG:
		/* A register of the function; a long double has no register. */
		reg = isel->vreg_map[operand->u.vreg];
		if (reg == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "value of a type that has no register");
		value = cg_opd_reg(reg, size);
		break;

	case IR_OPD_IMM:
		/* A constant is its low bits, as a signed value of the width. */
		value = cg_opd_imm(x64_sign_extend(operand->u.imm, size), size);
		break;

	case IR_OPD_GLOBAL:
		/* The address of a symbol is made in a register. */
		reg = x64_new_register(isel, X64_CLASS_GPR);
		x64_lower_global_address(isel, reg, operand->u.global.symbol, operand->u.global.offset);
		value = cg_opd_reg(reg, 8);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that is no value");
		value = cg_opd_none();
		break;
	}

	/* Succeeded: the value. */
	return value;
}

/* Returns the MIR memory operand of base plus offset. */
static struct cg_operand
x64_address(
	struct x64_isel *isel,
	const struct ir_operand *base,
	int64_t offset,
	unsigned size)
{
	struct cg_operand result;
	const struct ir_inst *definition;
	const struct ir_symbol *symbol;
	cg_reg base_reg;
	cg_reg far_reg;
	int local;

	base_reg = CG_REG_NONE;

	/* Finds the register or the symbol the address is made of. */
	switch (base->kind) {
	case IR_OPD_GLOBAL:
		/* A bound symbol of this module is reached relative to the program counter. */
		symbol = ir_symbol_at(isel->module, base->u.global.symbol);
		local = 0;
		if (!symbol->thread_local)
			local = x64_symbol_is_local(isel->module, base->u.global.symbol);

		if (local) {
			result = cg_opd_symmem(base->u.global.symbol + 1, base->u.global.offset + offset, CG_REF_PCREL, size);
			return result;
		}

		/* Any other symbol's address is made in a register. */
		base_reg = x64_new_register(isel, X64_CLASS_GPR);
		x64_lower_global_address(isel, base_reg, base->u.global.symbol, base->u.global.offset);
		break;

	case IR_OPD_VREG:
		/* The address of a slot or of a bound symbol that was folded names its target directly. */
		definition = isel->folded_address[base->u.vreg];
		if (definition != NULL) {
			if (definition->op == IR_SLOTADDR) {
				result = cg_opd_slot((uint32_t)isel->slot_map[definition->slot], offset, size);
				return result;
			}

			result = cg_opd_symmem(definition->a[0].u.global.symbol + 1, definition->a[0].u.global.offset + offset, CG_REF_PCREL, size);
			return result;
		}

		base_reg = isel->vreg_map[base->u.vreg];
		break;

	case IR_OPD_IMM:
		/* A constant address is put in a register. */
		base_reg = x64_new_register(isel, X64_CLASS_GPR);
		x64_move_constant(isel, base_reg, base->u.imm, 8);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "operand that is no address");
		break;
	}

	/* An offset that fits a displacement is part of the operand. */
	if (x64_immediate_fits(offset, 8)) {
		result = cg_opd_mem(base_reg, CG_REG_NONE, 1, offset, size);
		return result;
	}

	/* A larger offset is added to the base in a register of its own. */
	far_reg = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_MOVABS, cg_opd_reg(far_reg, 8), cg_opd_imm(offset, 8));
	x64_emit2(isel, X64_ADD, cg_opd_reg(far_reg, 8), cg_opd_reg(base_reg, 8));

	/* Succeeded: the memory at the sum. */
	result = cg_opd_mem(far_reg, CG_REG_NONE, 1, 0, size);
	return result;
}

/* Lowers the address of a symbol: lea for local definitions, a GOT load otherwise. */
static void
x64_lower_global_address(
	struct x64_isel *isel,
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
		x64_lower_tls_address(isel, result, symbol, offset);
		return;
	}

	/* A symbol bound in this module is one lea from the program counter. */
	local = x64_symbol_is_local(isel->module, symbol);
	if (local) {
		x64_emit2(isel, X64_LEA, cg_opd_reg(result, 8), cg_opd_symmem(symbol + 1, offset, CG_REF_PCREL, 8));
		return;
	}

	/* Any other symbol's address is read from its GOT slot, and the offset is added to it. */
	x64_emit2(isel, X64_MOV, cg_opd_reg(result, 8), cg_opd_symmem(symbol + 1, 0, CG_REF_GOT, 8));
	if (offset == 0)
		return;

	if (x64_immediate_fits(offset, 8)) {
		x64_emit2(isel, X64_ADD, cg_opd_reg(result, 8), cg_opd_imm(offset, 8));
		return;
	}

	far_reg = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_MOVABS, cg_opd_reg(far_reg, 8), cg_opd_imm(offset, 8));
	x64_emit2(isel, X64_ADD, cg_opd_reg(result, 8), cg_opd_reg(far_reg, 8));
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
x64_symbol_is_local(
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

/* Moves a constant into a register with the shortest form. */
static void
x64_move_constant(
	struct x64_isel *isel,
	cg_reg dst,
	uint64_t value,
	unsigned size)
{
	int64_t signed_value;

	/* The constant as the signed value of the width. */
	signed_value = x64_sign_extend(value, size);

	/* A 64-bit constant that does not fit a sign-extended 32-bit immediate needs the long form. */
	if (size == 8 && !x64_immediate_fits(signed_value, 8)) {
		x64_emit2(isel, X64_MOVABS, cg_opd_reg(dst, 8), cg_opd_imm(signed_value, 8));
		return;
	}

	/* Any other constant is an immediate move. */
	x64_emit2(isel, X64_MOV, cg_opd_reg(dst, size), cg_opd_imm(signed_value, size));
}

/* Returns a memory operand moved by extra bytes and accessing size bytes. */
static struct cg_operand
x64_memory_at(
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
x64_memory_address(
	struct x64_isel *isel,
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
	reg = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_LEA, cg_opd_reg(reg, 8), x64_memory_at(memory, 0, 8));

	/* Succeeded: the register that holds the address. */
	return reg;
}

/* Copies a block of memory inline in pieces of 8, 4, 2 and 1 bytes, or by a call to memcpy when it is large. */
static void
x64_copy_memory(
	struct x64_isel *isel,
	const struct cg_operand *dst,
	const struct cg_operand *src,
	uint64_t size)
{
	cg_reg temporary;
	cg_reg dst_reg;
	cg_reg src_reg;
	struct cg_operand destination_address;
	struct cg_operand source_address;
	struct cg_operand length;
	uint64_t offset;
	unsigned piece;

	/* A large block is copied by the library. */
	if (size > X64_INLINE_BLOCK_LIMIT) {
		dst_reg = x64_memory_address(isel, dst);
		src_reg = x64_memory_address(isel, src);
		destination_address = cg_opd_reg(dst_reg, 8);
		source_address = cg_opd_reg(src_reg, 8);
		length = cg_opd_imm((int64_t)size, 8);
		x64_lower_runtime_call(isel, "memcpy", &destination_address, &source_address, &length);
		return;
	}

	/* Moves the block through one general register, a piece at a time from the low end. */
	temporary = x64_new_register(isel, X64_CLASS_GPR);
	offset = 0;
	while (offset < size) {
		piece = 1;
		if (size - offset >= 8)
			piece = 8;
		else if (size - offset >= 4)
			piece = 4;
		else if (size - offset >= 2)
			piece = 2;

		x64_emit2(isel, X64_MOV, cg_opd_reg(temporary, piece), x64_memory_at(src, (int64_t)offset, piece));
		x64_emit2(isel, X64_MOV, x64_memory_at(dst, (int64_t)offset, piece), cg_opd_reg(temporary, piece));
		offset += piece;
	}
}

/* Fills a block of memory inline with the bytes of a register, a piece of 8, 4, 2 or 1 bytes at a time. */
static void
x64_fill_memory(
	struct x64_isel *isel,
	const struct cg_operand *dst,
	cg_reg pattern,
	uint64_t size)
{
	uint64_t offset;
	unsigned piece;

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

		x64_emit2(isel, X64_MOV, x64_memory_at(dst, (int64_t)offset, piece), cg_opd_reg(pattern, piece));
		offset += piece;
	}
}

/* Moves a scalar of a type into a register from a register or memory operand. */
static void
x64_copy_value(
	struct x64_isel *isel,
	enum ir_type type,
	cg_reg dst,
	const struct cg_operand *source)
{
	unsigned size;

	size = ir_type_size(type);

	/* A float or double uses the scalar move of its width; an integer the move of its size. */
	if (type == IR_F32) {
		x64_emit2(isel, X64_MOVSS, cg_opd_reg(dst, 4), *source);
		return;
	}

	if (type == IR_F64) {
		x64_emit2(isel, X64_MOVSD, cg_opd_reg(dst, 8), *source);
		return;
	}

	x64_emit2(isel, X64_MOV, cg_opd_reg(dst, size), *source);
}

/*
 * Tells whether a comparison and the conditional branch after it become one
 * compare and jump: the branch tests nothing but the comparison's result,
 * and that result has no other use.
 */
static int
x64_branch_fused(
	const struct x64_isel *isel,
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

/* Lowers a copy of a register, a constant or a symbol address. */
static void
x64_lower_copy(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	struct cg_operand destination_memory;
	struct cg_operand source_memory;
	cg_reg result;
	unsigned size;
	unsigned move_size;

	/* A long double is copied between its two slots. */
	if (inst->type == IR_F80) {
		destination_memory = cg_opd_slot((uint32_t)isel->f80_slot[inst->result], 0, 10);
		source_memory = cg_opd_slot((uint32_t)isel->f80_slot[inst->a[0].u.vreg], 0, 10);
		x64_copy_memory(isel, &destination_memory, &source_memory, 10);
		return;
	}

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);

	/* The address of a symbol is made in the result. */
	if (inst->a[0].kind == IR_OPD_GLOBAL) {
		x64_lower_global_address(isel, result, inst->a[0].u.global.symbol, inst->a[0].u.global.offset);
		return;
	}

	source = x64_value(isel, &inst->a[0], inst->type);

	/* A float or double is copied whole between XMM registers. */
	if (inst->type == IR_F32 || inst->type == IR_F64) {
		if (source.u.reg != result)
			x64_emit2(isel, X64_MOVAPS, cg_opd_reg(result, 16), cg_opd_reg(source.u.reg, 16));
		return;
	}

	/* A constant is moved in as an immediate. */
	if (source.kind == CG_OPD_IMM) {
		x64_move_constant(isel, result, (uint64_t)source.u.imm, size);
		return;
	}

	/* A register is moved unless it is the result itself; with wide-copy the move spans all 64 bits so allocation may drop it. */
	move_size = size;
	if ((isel->func->passes & IR_PASS_WIDE_COPY) != 0)
		move_size = 8;

	if (source.u.reg != result)
		x64_emit2(isel, X64_MOV, cg_opd_reg(result, move_size), cg_opd_reg(source.u.reg, move_size));
}

/* Lowers an integer constant: xor for zero, an immediate move otherwise. */
static void
x64_lower_constant(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	cg_reg result;
	unsigned size;
	int64_t value;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);
	value = x64_sign_extend(inst->imm_low, size);

	/* Zero is made without an immediate; the instruction defines the register and reads none. */
	if (value == 0) {
		x64_emit1(isel, X64_ZERO, cg_opd_reg(result, 4));
		return;
	}

	/* Any other constant is an immediate move, in the long form when it needs 64 bits. */
	x64_move_constant(isel, result, (uint64_t)value, size);
}

/*
 * Lowers a two-address operation: copies the first operand into the result
 * and operates on it with the second.  When the second operand is the result
 * register itself, the operation is done in a new register and moved after.
 */
static void
x64_two_address(
	struct x64_isel *isel,
	uint32_t opcode,
	cg_reg result,
	unsigned size,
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
		target = x64_new_register(isel, X64_CLASS_GPR);

	/*
	 * Puts the first operand in the target unless it is there already.  The
	 * copy is a full-width move whatever the size, so the allocator may drop it
	 * when both get one register: the operation that follows writes the low
	 * size bytes, and the bits above them are not part of the value (a 32-bit
	 * operation clears them, and a zero extension is an instruction of its
	 * own).
	 */
	if (first.kind == CG_OPD_IMM)
		x64_move_constant(isel, target, (uint64_t)first.u.imm, size);
	else if (first.u.reg != target)
		x64_emit2(isel, X64_MOV, cg_opd_reg(target, 8), cg_opd_reg(first.u.reg, 8));

	/* Operates on the target with the second operand. */
	x64_emit2(isel, opcode, cg_opd_reg(target, size), second);

	/* Moves the answer to the result when it was made elsewhere. */
	if (target != result)
		x64_emit2(isel, X64_MOV, cg_opd_reg(result, size), cg_opd_reg(target, size));
}

/* Lowers a two-address integer operation. */
static void
x64_lower_binary(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_inst *load_inst;
	struct cg_operand first;
	struct cg_operand second;
	uint32_t opcode;
	unsigned size;

	size = ir_type_size(inst->type);
	load_inst = NULL;
	if (isel->folded_load != NULL)
		load_inst = isel->folded_load[isel->current_inst_id];

	if (load_inst != NULL) {
		second = x64_load_store_address(isel, load_inst, isel->folded_load_id[isel->current_inst_id], size);
		if (inst->a[1].kind == IR_OPD_VREG && inst->a[1].u.vreg == load_inst->result)
			first = x64_value(isel, &inst->a[0], inst->type);
		else
			first = x64_value(isel, &inst->a[1], inst->type);
	} else {
		first = x64_value(isel, &inst->a[0], inst->type);
		second = x64_encodable_value(isel, &inst->a[1], inst->type);
	}

	/* Picks the instruction. */
	switch (inst->op) {
	case IR_ADD:
		opcode = X64_ADD;
		break;

	case IR_SUB:
		opcode = X64_SUB;
		break;

	case IR_AND:
		opcode = X64_AND;
		break;

	case IR_OR:
		opcode = X64_OR;
		break;

	default:
		opcode = X64_XOR;
		break;
	}

	x64_two_address(isel, opcode, isel->vreg_map[inst->result], size, first, second);
}

/* Lowers a negation or a complement. */
static void
x64_lower_unary(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	cg_reg result;
	unsigned size;
	uint32_t opcode;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);
	source = x64_value(isel, &inst->a[0], inst->type);

	/* Puts the operand in the result unless it is there already, by a full-width move as in x64_two_address. */
	if (source.kind == CG_OPD_IMM)
		x64_move_constant(isel, result, (uint64_t)source.u.imm, size);
	else if (source.u.reg != result)
		x64_emit2(isel, X64_MOV, cg_opd_reg(result, 8), cg_opd_reg(source.u.reg, 8));

	/* Negates or complements the result in place. */
	opcode = X64_NOT;
	if (inst->op == IR_NEG)
		opcode = X64_NEG;

	x64_emit1(isel, opcode, cg_opd_reg(result, size));
}

/*
 * Widens a value of a narrow integer type to 32 bits in a new register, by
 * sign or zero extension.
 */
static cg_reg
x64_widen_to_32(
	struct x64_isel *isel,
	const struct ir_operand *operand,
	enum ir_type type,
	int is_signed)
{
	struct cg_operand value;
	cg_reg wide;
	unsigned size;
	uint64_t constant;

	size = ir_type_size(type);
	wide = x64_new_register(isel, X64_CLASS_GPR);
	value = x64_value(isel, operand, type);

	/* A constant is extended here, and moved in as a 32-bit constant. */
	if (value.kind == CG_OPD_IMM) {
		constant = (uint64_t)value.u.imm;
		if (!is_signed)
			constant &= ((uint64_t)1 << (size * 8)) - 1;

		x64_move_constant(isel, wide, constant, 4);
		return wide;
	}

	/* A register is extended by one instruction. */
	if (is_signed)
		x64_emit2(isel, X64_MOVSX, cg_opd_reg(wide, 4), value);
	else
		x64_emit2(isel, X64_MOVZX, cg_opd_reg(wide, 4), value);

	/* Succeeded: the 32-bit register. */
	return wide;
}

/* Lowers a multiplication. */
static void
x64_lower_multiply(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_inst *load_inst;
	struct cg_operand first;
	struct cg_operand second;
	struct cg_operand swap;
	cg_reg result;
	cg_reg wide_first;
	cg_reg wide_second;
	cg_reg product;
	unsigned size;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);
	load_inst = NULL;
	if (isel->folded_load != NULL)
		load_inst = isel->folded_load[isel->current_inst_id];

	if (load_inst != NULL) {
		second = x64_load_store_address(isel, load_inst, isel->folded_load_id[isel->current_inst_id], size);
		if (inst->a[1].kind == IR_OPD_VREG && inst->a[1].u.vreg == load_inst->result)
			first = x64_value(isel, &inst->a[0], inst->type);
		else
			first = x64_value(isel, &inst->a[1], inst->type);

		if (first.kind == CG_OPD_IMM && x64_immediate_fits(first.u.imm, size)) {
			x64_emit3(isel, X64_IMUL3, cg_opd_reg(result, size), second, first);
			return;
		}

		first = x64_force_register(isel, first);
		x64_two_address(isel, X64_IMUL2, result, size, first, second);
		return;
	}

	/* An 8-bit product is made in 32 bits, since the multiply has no 8-bit two-operand form, and its low byte is kept. */
	if (size == 1) {
		wide_first = x64_widen_to_32(isel, &inst->a[0], inst->type, 1);
		if (inst->a[1].kind == IR_OPD_IMM) {
			product = x64_new_register(isel, X64_CLASS_GPR);
			x64_emit3(isel, X64_IMUL3, cg_opd_reg(product, 4), cg_opd_reg(wide_first, 4), cg_opd_imm(x64_sign_extend(inst->a[1].u.imm, 1), 4));
		} else {
			wide_second = x64_widen_to_32(isel, &inst->a[1], inst->type, 1);
			x64_emit2(isel, X64_IMUL2, cg_opd_reg(wide_first, 4), cg_opd_reg(wide_second, 4));
			product = wide_first;
		}

		x64_emit2(isel, X64_MOV, cg_opd_reg(result, 1), cg_opd_reg(product, 1));
		return;
	}

	first = x64_value(isel, &inst->a[0], inst->type);
	second = x64_value(isel, &inst->a[1], inst->type);

	/* A constant factor goes second, where the three-operand form takes it. */
	if (first.kind == CG_OPD_IMM && second.kind != CG_OPD_IMM) {
		swap = first;
		first = second;
		second = swap;
	}

	/* A factor that fits an immediate is multiplied into the result in one instruction. */
	if (second.kind == CG_OPD_IMM && x64_immediate_fits(second.u.imm, size)) {
		first = x64_force_register(isel, first);
		x64_emit3(isel, X64_IMUL3, cg_opd_reg(result, size), first, second);
		return;
	}

	/* Any other product multiplies a register into a copy of the first factor. */
	second = x64_force_register(isel, second);
	x64_two_address(isel, X64_IMUL2, result, size, first, second);
}

/* Lowers division and remainder through rax and rdx. */
static void
x64_lower_division(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand dividend;
	struct cg_operand divisor;
	cg_reg result;
	cg_reg wide;
	unsigned size;
	unsigned work_size;
	int is_signed;
	int wants_remainder;
	cg_reg answer;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);
	work_size = size;
	is_signed = 0;
	if (inst->op == IR_SDIV || inst->op == IR_SREM)
		is_signed = 1;

	wants_remainder = 0;
	if (inst->op == IR_SREM || inst->op == IR_UREM)
		wants_remainder = 1;

	/* An 8-bit or 16-bit division is done in 32 bits, since that is the narrowest the divide takes with a 32-bit dividend. */
	if (size < 4) {
		work_size = 4;
		wide = x64_widen_to_32(isel, &inst->a[0], inst->type, is_signed);
		dividend = cg_opd_reg(wide, 4);
		wide = x64_widen_to_32(isel, &inst->a[1], inst->type, is_signed);
		divisor = cg_opd_reg(wide, 4);
	} else {
		dividend = x64_value(isel, &inst->a[0], inst->type);
		divisor = x64_register_value(isel, &inst->a[1], inst->type);
	}

	/* The dividend goes to rax. */
	if (dividend.kind == CG_OPD_IMM)
		x64_move_constant(isel, X64_RAX, (uint64_t)dividend.u.imm, work_size);
	else
		x64_emit2(isel, X64_MOV, cg_opd_reg(X64_RAX, work_size), dividend);

	/* The upper half of the dividend is the sign of rax, or zero. */
	if (is_signed && work_size == 8)
		x64_emit2(isel, X64_CQTO, cg_opd_reg(X64_RDX, 8), cg_opd_reg(X64_RAX, 8));
	else if (is_signed)
		x64_emit2(isel, X64_CLTD, cg_opd_reg(X64_RDX, 4), cg_opd_reg(X64_RAX, 4));
	else
		x64_emit1(isel, X64_ZERO, cg_opd_reg(X64_RDX, 4));

	/* Divides: the quotient is in rax and the remainder in rdx. */
	if (is_signed)
		x64_emit3(isel, X64_IDIV, cg_opd_reg(X64_RAX, work_size), cg_opd_reg(X64_RDX, work_size), divisor);
	else
		x64_emit3(isel, X64_DIV, cg_opd_reg(X64_RAX, work_size), cg_opd_reg(X64_RDX, work_size), divisor);

	/* Takes the answer from the register the operation leaves it in. */
	answer = X64_RAX;
	if (wants_remainder)
		answer = X64_RDX;

	x64_emit2(isel, X64_MOV, cg_opd_reg(result, size), cg_opd_reg(answer, size));
}

/* Lowers 64-bit high-half multiplication via one-operand mulq or imulq. */
static void
x64_lower_mulh(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand left;
	struct cg_operand right;
	cg_reg result;
	uint32_t opcode;

	/* Evaluates operands before moving left into rax. */
	result = isel->vreg_map[inst->result];
	left = x64_value(isel, &inst->a[0], IR_I64);
	right = x64_register_value(isel, &inst->a[1], IR_I64);

	if (left.kind == CG_OPD_IMM)
		x64_move_constant(isel, X64_RAX, (uint64_t)left.u.imm, 8);
	else
		x64_emit2(isel, X64_MOV, cg_opd_reg(X64_RAX, 8), left);

	opcode = X64_MUL1;
	if (inst->op == IR_MULHS)
		opcode = X64_IMUL1;

	/* Computes the 128-bit product in rdx:rax and moves the upper 64 bits from rdx. */
	x64_emit3(isel, opcode, cg_opd_reg(X64_RAX, 8), cg_opd_reg(X64_RDX, 8), right);
	x64_emit2(isel, X64_MOV, cg_opd_reg(result, 8), cg_opd_reg(X64_RDX, 8));
}

/* Lowers a shift with its count in cl or an immediate. */
static void
x64_lower_shift(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand value;
	struct cg_operand count;
	cg_reg result;
	unsigned size;
	uint32_t opcode;
	uint64_t amount;

	result = isel->vreg_map[inst->result];
	size = ir_type_size(inst->type);

	opcode = X64_SHL;
	if (inst->op == IR_LSHR)
		opcode = X64_SHR;
	else if (inst->op == IR_ASHR)
		opcode = X64_SAR;

	/* A variable count goes to rcx first, whole, since only cl is read. */
	if (inst->a[1].kind != IR_OPD_IMM) {
		count = x64_value(isel, &inst->a[1], inst->type);
		x64_emit2(isel, X64_MOV, cg_opd_reg(X64_RCX, 8), cg_opd_reg(count.u.reg, 8));
	}

	/* Puts the value in the result, by a full-width move as in x64_two_address. */
	value = x64_value(isel, &inst->a[0], inst->type);
	if (value.kind == CG_OPD_IMM)
		x64_move_constant(isel, result, (uint64_t)value.u.imm, size);
	else if (value.u.reg != result)
		x64_emit2(isel, X64_MOV, cg_opd_reg(result, 8), cg_opd_reg(value.u.reg, 8));

	/* Shifts by an immediate, which the hardware reads modulo the width, or by cl. */
	if (inst->a[1].kind == IR_OPD_IMM) {
		amount = inst->a[1].u.imm & ((uint64_t)size * 8 - 1);
		x64_emit2(isel, opcode, cg_opd_reg(result, size), cg_opd_imm((int64_t)amount, 1));
	} else {
		x64_emit2(isel, opcode, cg_opd_reg(result, size), cg_opd_reg(X64_RCX, 1));
	}
}

/* Lowers an integer comparison, fused with its branch when it is next. */
static void
x64_lower_icmp(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *branch)
{
	const struct ir_inst *load_inst;
	struct cg_operand first;
	struct cg_operand second;
	cg_reg flag;
	unsigned condition;
	unsigned size;

	if ((unsigned)inst->cond >= 10U)
		zc_internal_error(__FILE__, __LINE__, "integer comparison with a floating condition");

	condition = x64_icmp_condition[inst->cond];
	load_inst = NULL;
	if (isel->folded_load != NULL)
		load_inst = isel->folded_load[isel->current_inst_id];

	if (load_inst != NULL) {
		size = ir_type_size(inst->type);
		if (inst->a[0].kind == IR_OPD_VREG && inst->a[0].u.vreg == load_inst->result) {
			first = x64_load_store_address(isel, load_inst, isel->folded_load_id[isel->current_inst_id], size);
			second = x64_encodable_value(isel, &inst->a[1], inst->type);
		} else {
			first = x64_register_value(isel, &inst->a[0], inst->type);
			second = x64_load_store_address(isel, load_inst, isel->folded_load_id[isel->current_inst_id], size);
		}

		x64_emit2(isel, X64_CMP, first, second);
	} else {
		/* The first operand of a compare is a register or memory, so a constant goes to a register. */
		first = x64_register_value(isel, &inst->a[0], inst->type);
		second = x64_encodable_value(isel, &inst->a[1], inst->type);
		if ((isel->func->passes & IR_PASS_FOLD_LOAD) != 0 &&
		    first.kind == CG_OPD_REG &&
		    second.kind == CG_OPD_IMM &&
		    second.u.imm == 0)
			x64_emit2(isel, X64_TEST, first, first);
		else
			x64_emit2(isel, X64_CMP, first, second);
	}

	/* A fused branch jumps on the flags. */
	if (branch != NULL) {
		x64_emit2(isel, X64_JCC, cg_opd_imm((int64_t)condition, 4), cg_opd_block(x64_ir_block(isel, branch->a[1].u.block)));
		x64_emit1(isel, X64_JMP, cg_opd_block(x64_ir_block(isel, branch->a[2].u.block)));
		return;
	}

	/* Any other comparison makes its 0 or 1 from the flags. */
	flag = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_SETCC, cg_opd_reg(flag, 1), cg_opd_imm((int64_t)condition, 4));
	x64_emit2(isel, X64_MOVZX, cg_opd_reg(isel->vreg_map[inst->result], 4), cg_opd_reg(flag, 1));
}

/* Lowers sign extension, zero extension and truncation. */
static void
x64_lower_int_conversion(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	cg_reg result;
	unsigned to_size;
	unsigned from_size;
	unsigned wide_size;
	unsigned move_size;
	unsigned from_bits;
	unsigned src_width;
	int64_t value;

	result = isel->vreg_map[inst->result];
	to_size = ir_type_size(inst->type);
	from_size = ir_type_size(inst->from_type);
	source = x64_value(isel, &inst->a[0], inst->from_type);

	/* A constant is converted here. */
	if (source.kind == CG_OPD_IMM) {
		value = source.u.imm;
		if (inst->op == IR_ZEXT)
			value = (int64_t)((uint64_t)value & (((uint64_t)1 << (from_size * 8)) - 1));

		x64_move_constant(isel, result, (uint64_t)value, to_size);
		return;
	}

	/* Drops extensions whose input already has all upper bits zero. */
	if ((isel->func->passes & IR_PASS_DROP_EXTEND) != 0 &&
	    isel->vreg_widths != NULL &&
	    inst->a[0].kind == IR_OPD_VREG &&
	    (inst->op == IR_ZEXT || inst->op == IR_SEXT)) {
		from_bits = from_size * 8;
		src_width = isel->vreg_widths[inst->a[0].u.vreg];
		if ((inst->op == IR_ZEXT && src_width <= from_bits) ||
		    (inst->op == IR_SEXT && src_width <= from_bits - 1)) {
			x64_emit2(isel, X64_MOV, cg_opd_reg(result, 8), cg_opd_reg(source.u.reg, 8));
			return;
		}
	}

	/* Converts a register by the kind of conversion. */
	if (inst->op == IR_SEXT) {
		x64_emit2(isel, X64_MOVSX, cg_opd_reg(result, to_size), source);
	} else if (inst->op == IR_TRUNC) {
		move_size = to_size;
		if ((isel->func->passes & IR_PASS_WIDE_COPY) != 0)
			move_size = 8;

		x64_emit2(isel, X64_MOV, cg_opd_reg(result, move_size), cg_opd_reg(source.u.reg, move_size));
	} else if (from_size == 4) {
		/* A 32-bit move clears the upper half, so this is the zero extension; it is not a copy that may be dropped. */
		x64_emit2(isel, X64_ZEXT32, cg_opd_reg(result, 4), source);
	} else {
		/* Writing 32 bits clears the upper half of a 64-bit result as well. */
		wide_size = to_size;
		if (to_size == 8 || ((isel->func->passes & IR_PASS_DROP_EXTEND) != 0 && to_size < 4))
			wide_size = 4;

		x64_emit2(isel, X64_MOVZX, cg_opd_reg(result, wide_size), source);
	}
}

/*
 * Returns the MIR memory operand for a LOAD or STORE at inst_id, using its
 * folded base + index * scale + disp form when present.
 */
struct cg_operand
x64_load_store_address(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	uint32_t inst_id,
	unsigned size)
{
	const struct x64_mem_form *form;

	if (isel->mem_form != NULL && isel->mem_form[inst_id].scale != 0) {
		form = &isel->mem_form[inst_id];
		return cg_opd_mem(isel->vreg_map[form->base],
				  isel->vreg_map[form->index],
				  form->scale,
				  form->disp,
				  size);
	}

	return x64_address(isel, &inst->a[0], inst->offset, size);
}

/* Lowers a load of each size. */
static void
x64_lower_load(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	struct cg_operand destination;
	unsigned size;

	/* A long double is copied from memory to its slot, ten bytes. */
	if (inst->type == IR_F80) {
		source = x64_address(isel, &inst->a[0], inst->offset, 10);
		destination = cg_opd_slot((uint32_t)isel->f80_slot[inst->result], 0, 10);
		x64_copy_memory(isel, &destination, &source, 10);
		return;
	}

	/* Any other scalar is one move of its size, or zero-extending when drop-extend is active so upper bits are clear. */
	size = ir_type_size(inst->type);
	source = x64_load_store_address(isel, inst, isel->current_inst_id, size);
	if ((isel->func->passes & IR_PASS_DROP_EXTEND) != 0 && (size == 1 || size == 2)) {
		x64_emit2(isel, X64_MOVZX, cg_opd_reg(isel->vreg_map[inst->result], 4), source);
		return;
	}

	x64_copy_value(isel, inst->type, isel->vreg_map[inst->result], &source);
}

/* Tells whether an IR_LOAD and the following ZEXT or SEXT combine into one extending load. */
static int
x64_load_extend_fused(
	const struct x64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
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

	/* Succeeded: the load and extension lower as one instruction. */
	return 1;
}

/* Lowers a fused IR_LOAD followed immediately by IR_ZEXT or IR_SEXT into one instruction. */
static void
x64_lower_load_extend(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	const struct ir_inst *next)
{
	struct cg_operand source;
	cg_reg result;
	unsigned from_size;
	unsigned to_size;
	unsigned dst_size;

	result = isel->vreg_map[next->result];
	from_size = ir_type_size(inst->type);
	to_size = ir_type_size(next->type);
	source = x64_load_store_address(isel, inst, isel->current_inst_id, from_size);

	/* Zero-extending loads clear all bits above the memory access through a 32-bit write. */
	if (next->op == IR_ZEXT) {
		if (from_size < 4)
			x64_emit2(isel, X64_MOVZX, cg_opd_reg(result, 4), source);
		else
			x64_emit2(isel, X64_MOV, cg_opd_reg(result, 4), source);
		return;
	}

	/* Sign-extending loads write 32 bits for I16/I32 and 64 bits for I64. */
	dst_size = 4;
	if (to_size == 8)
		dst_size = 8;

	x64_emit2(isel, X64_MOVSX, cg_opd_reg(result, dst_size), source);
}

/* Lowers a store of each size. */
static void
x64_lower_store(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand destination;
	struct cg_operand source;
	struct cg_operand value;
	unsigned size;

	/* A long double is copied from its slot to memory, ten bytes. */
	if (inst->type == IR_F80) {
		destination = x64_address(isel, &inst->a[0], inst->offset, 10);
		source = cg_opd_slot((uint32_t)isel->f80_slot[inst->a[1].u.vreg], 0, 10);
		x64_copy_memory(isel, &destination, &source, 10);
		return;
	}

	size = ir_type_size(inst->type);
	value = x64_encodable_value(isel, &inst->a[1], inst->type);
	destination = x64_load_store_address(isel, inst, isel->current_inst_id, size);

	/* A float or double uses the scalar move of its width. */
	if (inst->type == IR_F32) {
		x64_emit2(isel, X64_MOVSS, destination, value);
		return;
	}

	if (inst->type == IR_F64) {
		x64_emit2(isel, X64_MOVSD, destination, value);
		return;
	}

	/* An integer is one move of its size, from a register or an immediate. */
	x64_emit2(isel, X64_MOV, destination, value);
}

/* Lowers a block copy inline or as a call to memcpy. */
static void
x64_lower_memcpy(
	struct x64_isel *isel,
	const struct ir_operand *dst,
	const struct ir_operand *src,
	uint64_t size,
	unsigned align)
{
	struct cg_operand destination;
	struct cg_operand source;

	/* The pieces are written in sizes the machine accepts at any address, so the alignment is not needed. */
	ZC_UNUSED_PARAMETER(align);

	destination = x64_address(isel, dst, 0, 8);
	source = x64_address(isel, src, 0, 8);
	x64_copy_memory(isel, &destination, &source, size);
}

/* Lowers a block fill inline or as a call to memset. */
static void
x64_lower_memset(
	struct x64_isel *isel,
	const struct ir_operand *dst,
	const struct ir_operand *byte,
	uint64_t size,
	unsigned align)
{
	struct cg_operand destination;
	struct cg_operand value;
	struct cg_operand destination_address;
	struct cg_operand length;
	cg_reg pattern;
	cg_reg ones;
	cg_reg dst_reg;
	uint64_t byte_value;

	/* The pieces are written in sizes the machine accepts at any address, so the alignment is not needed. */
	ZC_UNUSED_PARAMETER(align);

	destination = x64_address(isel, dst, 0, 8);
	value = x64_value(isel, byte, IR_I32);

	/* A large fill is done by the library. */
	if (size > X64_INLINE_BLOCK_LIMIT) {
		dst_reg = x64_memory_address(isel, &destination);
		destination_address = cg_opd_reg(dst_reg, 8);
		length = cg_opd_imm((int64_t)size, 8);
		x64_lower_runtime_call(isel, "memset", &destination_address, &value, &length);
		return;
	}

	pattern = x64_new_register(isel, X64_CLASS_GPR);

	/* A constant byte is repeated into all eight bytes of a register at compile time. */
	if (value.kind == CG_OPD_IMM) {
		byte_value = (uint64_t)value.u.imm & 0xffU;
		x64_move_constant(isel, pattern, byte_value * X64_BYTE_ONES, 8);
		x64_fill_memory(isel, &destination, pattern, size);
		return;
	}

	/* A byte in a register is repeated by multiplying it by 0x0101010101010101. */
	ones = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_MOVZX, cg_opd_reg(pattern, 4), cg_opd_reg(value.u.reg, 1));
	x64_emit2(isel, X64_MOVABS, cg_opd_reg(ones, 8), cg_opd_imm((int64_t)X64_BYTE_ONES, 8));
	x64_emit2(isel, X64_IMUL2, cg_opd_reg(pattern, 8), cg_opd_reg(ones, 8));
	x64_fill_memory(isel, &destination, pattern, size);
}

/* Lowers a stack allocation. */
static void
x64_lower_alloca(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand size;
	cg_reg rounded;

	/* The stack is kept 16-byte aligned, which is as much as this lowering can give. */
	if (inst->align > 16)
		zc_error(isel->diag, &inst->loc, "%s: an alloca aligned to more than 16 bytes is not supported", isel->out->name);

	/* Rounds the size up to a multiple of 16. */
	size = x64_value(isel, &inst->a[0], IR_I64);
	rounded = x64_new_register(isel, X64_CLASS_GPR);
	if (size.kind == CG_OPD_IMM)
		x64_move_constant(isel, rounded, (uint64_t)size.u.imm, 8);
	else
		x64_emit2(isel, X64_MOV, cg_opd_reg(rounded, 8), size);

	x64_emit2(isel, X64_ADD, cg_opd_reg(rounded, 8), cg_opd_imm(15, 8));
	x64_emit2(isel, X64_AND, cg_opd_reg(rounded, 8), cg_opd_imm(-16, 8));

	/* Moves the stack pointer down; the block is at the bottom of what is left, above the outgoing arguments. */
	x64_emit2(isel, X64_SUB, cg_opd_reg(X64_RSP, 8), cg_opd_reg(rounded, 8));
	x64_emit1(isel, X64_ALLOCA_ADDR, cg_opd_reg(isel->vreg_map[inst->result], 8));

	/* The slots stay reachable from the frame pointer while the stack pointer moves. */
	isel->out->needs_frame_pointer = 1;
}

/* Loads a value of size bytes in pieces that do not read past it. */
static void
x64_load_pieces(
	struct x64_isel *isel,
	cg_reg dst,
	const struct cg_operand *address,
	unsigned size)
{
	cg_reg piece_reg;
	unsigned offset;
	unsigned piece;
	int first;

	/* A power of two is one load; a smaller one is zero-extended. */
	if (size == 8) {
		x64_emit2(isel, X64_MOV, cg_opd_reg(dst, 8), x64_memory_at(address, 0, 8));
		return;
	}

	if (size == 4) {
		x64_emit2(isel, X64_MOV, cg_opd_reg(dst, 4), x64_memory_at(address, 0, 4));
		return;
	}

	if (size == 2 || size == 1) {
		x64_emit2(isel, X64_MOVZX, cg_opd_reg(dst, 4), x64_memory_at(address, 0, size));
		return;
	}

	/* A size of 3, 5, 6 or 7 is loaded as pieces of 4, 2 and 1 bytes that are shifted into place and or-ed together. */
	offset = 0;
	first = 1;
	while (offset < size) {
		piece = 1;
		if (size - offset >= 4)
			piece = 4;
		else if (size - offset >= 2)
			piece = 2;

		piece_reg = dst;
		if (!first)
			piece_reg = x64_new_register(isel, X64_CLASS_GPR);

		if (piece == 4)
			x64_emit2(isel, X64_MOV, cg_opd_reg(piece_reg, 4), x64_memory_at(address, (int64_t)offset, 4));
		else
			x64_emit2(isel, X64_MOVZX, cg_opd_reg(piece_reg, 4), x64_memory_at(address, (int64_t)offset, piece));

		if (!first) {
			x64_emit2(isel, X64_SHL, cg_opd_reg(piece_reg, 8), cg_opd_imm((int64_t)offset * 8, 1));
			x64_emit2(isel, X64_OR, cg_opd_reg(dst, 8), cg_opd_reg(piece_reg, 8));
		}

		first = 0;
		offset += piece;
	}
}

/* Stores a value of size bytes in pieces that do not write past it. */
static void
x64_store_pieces(
	struct x64_isel *isel,
	const struct cg_operand *address,
	cg_reg src,
	unsigned size)
{
	cg_reg shifted;
	unsigned offset;
	unsigned piece;

	/* A power of two is one store of the low bytes of the register. */
	if (size == 8 || size == 4 || size == 2 || size == 1) {
		x64_emit2(isel, X64_MOV, x64_memory_at(address, 0, size), cg_opd_reg(src, size));
		return;
	}

	/* A size of 3, 5, 6 or 7 is stored as pieces of 4, 2 and 1 bytes, each shifted down to the low end of a register. */
	offset = 0;
	while (offset < size) {
		piece = 1;
		if (size - offset >= 4)
			piece = 4;
		else if (size - offset >= 2)
			piece = 2;

		if (offset == 0) {
			x64_emit2(isel, X64_MOV, x64_memory_at(address, 0, piece), cg_opd_reg(src, piece));
		} else {
			shifted = x64_new_register(isel, X64_CLASS_GPR);
			x64_emit2(isel, X64_MOV, cg_opd_reg(shifted, 8), cg_opd_reg(src, 8));
			x64_emit2(isel, X64_SHR, cg_opd_reg(shifted, 8), cg_opd_imm((int64_t)offset * 8, 1));
			x64_emit2(isel, X64_MOV, x64_memory_at(address, (int64_t)offset, piece), cg_opd_reg(shifted, piece));
		}

		offset += piece;
	}
}

/* Loads one eightbyte of an object into a register by the class of the eightbyte. */
static void
x64_load_part(
	struct x64_isel *isel,
	cg_reg dst,
	const struct x64_part *part,
	const struct cg_operand *object)
{
	struct cg_operand source;

	/* A general register part is loaded in pieces that stay inside the object. */
	if (!part->is_sse) {
		source = x64_memory_at(object, (int64_t)part->value_offset, part->size);
		x64_load_pieces(isel, dst, &source, part->size);
		return;
	}

	/* An SSE part is a double or a float pair (8 bytes) or one float (4 bytes). */
	if (part->size == 8) {
		x64_emit2(isel, X64_MOVSD, cg_opd_reg(dst, 8), x64_memory_at(object, (int64_t)part->value_offset, 8));
		return;
	}

	x64_emit2(isel, X64_MOVSS, cg_opd_reg(dst, 4), x64_memory_at(object, (int64_t)part->value_offset, 4));
}

/* Stores one eightbyte held in a register into an object, writing only the bytes that belong to it. */
static void
x64_store_part(
	struct x64_isel *isel,
	const struct cg_operand *object,
	const struct x64_part *part,
	cg_reg src)
{
	struct cg_operand destination;

	/* A general register part is stored in pieces that stay inside the object. */
	destination = x64_memory_at(object, (int64_t)part->value_offset, part->size);
	if (!part->is_sse) {
		x64_store_pieces(isel, &destination, src, part->size);
		return;
	}

	/* An SSE part is a double or a float pair (8 bytes) or one float (4 bytes). */
	if (part->size == 8)
		x64_emit2(isel, X64_MOVSD, destination, cg_opd_reg(src, 8));
	else
		x64_emit2(isel, X64_MOVSS, destination, cg_opd_reg(src, 4));
}

/* Returns the call target operand of a symbol: a direct call when it is bound here, through the PLT otherwise. */
static struct cg_operand
x64_call_target(
	struct x64_isel *isel,
	uint32_t symbol)
{
	struct cg_operand target;
	int local;

	/* A symbol bound in this module is called directly. */
	local = x64_symbol_is_local(isel->module, symbol);
	if (local)
		target = cg_opd_sym(symbol + 1, 0, CG_REF_PCREL);
	else
		target = cg_opd_sym(symbol + 1, 0, CG_REF_CALL);

	/* Succeeded: the target. */
	return target;
}

/* Calls a function of the target's runtime (memcpy, memset) with three 64-bit arguments and no result. */
static void
x64_lower_runtime_call(
	struct x64_isel *isel,
	const char *name,
	const struct cg_operand *first,
	const struct cg_operand *second,
	const struct cg_operand *third)
{
	struct x64_call_request request;
	enum ir_type types[3];
	enum ir_ext exts[3];
	const struct ir_agg *aggs[3];
	struct cg_operand values[3];
	uint32_t symbol;
	unsigned number;

	/* The three values are the arguments, each as a full 64-bit register or constant. */
	values[0] = *first;
	values[1] = *second;
	values[2] = *third;
	for (number = 0;
	     number < 3;
	     number++) {
		types[number] = IR_I64;
		exts[number] = IR_EXT_NONE;
		aggs[number] = NULL;
		values[number].size = 8;
	}

	/* Finds the function the module was started with. */
	symbol = ir_module_runtime_symbol(isel->module, name);

	/* Describes the call and lowers it like any other. */
	memset(&request, 0, sizeof(request));
	request.callee = x64_call_target(isel, symbol);
	request.arg_count = 3;
	request.types = types;
	request.exts = exts;
	request.aggs = aggs;
	request.values = values;
	request.ret_type = IR_VOID;
	request.result = CG_REG_NONE;
	request.result_slot = -1;
	request.result_memory = cg_opd_none();
	x64_emit_call(isel, &request);
}

/* Returns the mask of result registers a return reads: bit 0 rax, 1 rdx, 2 xmm0, 3 xmm1. */
static uint32_t
x64_return_mask(
	const struct x64_arg_loc *loc)
{
	uint32_t mask;
	unsigned number;

	/* Adds the bit of each register a part comes back in. */
	mask = 0;
	for (number = 0;
	     number < loc->part_count;
	     number++) {
		if (loc->parts[number].reg == X64_RAX)
			mask |= 1U;
		else if (loc->parts[number].reg == X64_RDX)
			mask |= 2U;
		else if (loc->parts[number].reg == X64_XMM0)
			mask |= 4U;
		else if (loc->parts[number].reg == X64_XMM1)
			mask |= 8U;
	}

	/* Succeeded: the mask. */
	return mask;
}

/* Stores one argument that the calling convention puts on the stack, at its place in the outgoing area. */
static void
x64_store_stack_argument(
	struct x64_isel *isel,
	const struct x64_call_request *request,
	unsigned number,
	const struct x64_arg_loc *loc)
{
	enum ir_type type;
	const struct cg_operand *value;
	struct cg_operand destination;
	struct cg_operand operand;
	cg_reg widened;
	enum ir_ext ext;
	unsigned size;
	int64_t constant;

	type = request->types[number];
	value = &request->values[number];

	/* An aggregate and a long double are copied whole. */
	if (type == IR_BLK) {
		destination = cg_opd_mem(X64_RSP, CG_REG_NONE, 1, (int64_t)loc->stack_offset, 8);
		x64_copy_memory(isel, &destination, value, request->aggs[number]->size);
		return;
	}

	if (type == IR_F80) {
		destination = cg_opd_mem(X64_RSP, CG_REG_NONE, 1, (int64_t)loc->stack_offset, 8);
		x64_copy_memory(isel, &destination, value, 10);
		return;
	}

	size = ir_type_size(type);
	destination = cg_opd_mem(X64_RSP, CG_REG_NONE, 1, (int64_t)loc->stack_offset, size);

	/* A float or double uses the scalar move of its width. */
	if (type == IR_F32) {
		x64_emit2(isel, X64_MOVSS, destination, *value);
		return;
	}

	if (type == IR_F64) {
		x64_emit2(isel, X64_MOVSD, destination, *value);
		return;
	}

	/* A narrow integer is widened to 32 bits by the signedness of its C type before it is stored. */
	ext = request->exts[number];
	if (size < 4 && ext != IR_EXT_NONE) {
		destination.size = 4;
		if (value->kind == CG_OPD_IMM) {
			constant = value->u.imm;
			if (ext == IR_EXT_ZERO)
				constant = (int64_t)((uint64_t)constant & (((uint64_t)1 << (size * 8)) - 1));

			x64_emit2(isel, X64_MOV, destination, cg_opd_imm(constant, 4));
			return;
		}

		widened = x64_new_register(isel, X64_CLASS_GPR);
		if (ext == IR_EXT_SIGN)
			x64_emit2(isel, X64_MOVSX, cg_opd_reg(widened, 4), *value);
		else
			x64_emit2(isel, X64_MOVZX, cg_opd_reg(widened, 4), *value);

		x64_emit2(isel, X64_MOV, destination, cg_opd_reg(widened, 4));
		return;
	}

	/* Any other integer is stored as it is, from a register or an immediate the store can encode. */
	operand = x64_force_encodable(isel, *value);
	x64_emit2(isel, X64_MOV, destination, operand);
}

/* Puts one argument that the calling convention puts in registers into them. */
static void
x64_place_register_argument(
	struct x64_isel *isel,
	const struct x64_call_request *request,
	unsigned number,
	const struct x64_arg_loc *loc)
{
	enum ir_type type;
	const struct cg_operand *value;
	const struct x64_part *part;
	enum ir_ext ext;
	unsigned size;
	unsigned part_number;
	int64_t constant;

	type = request->types[number];
	value = &request->values[number];

	/* An aggregate is loaded eightbyte by eightbyte into the registers of its parts. */
	if (type == IR_BLK) {
		for (part_number = 0;
		     part_number < loc->part_count;
		     part_number++)
			x64_load_part(isel, loc->parts[part_number].reg, &loc->parts[part_number], value);
		return;
	}

	part = &loc->parts[0];
	size = ir_type_size(type);

	/* A float or double goes to its XMM register. */
	if (type == IR_F32) {
		x64_emit2(isel, X64_MOVSS, cg_opd_reg(part->reg, 4), *value);
		return;
	}

	if (type == IR_F64) {
		x64_emit2(isel, X64_MOVSD, cg_opd_reg(part->reg, 8), *value);
		return;
	}

	/* A narrow integer is widened to 32 bits by the signedness of its C type. */
	ext = request->exts[number];
	if (size < 4 && ext != IR_EXT_NONE) {
		if (value->kind == CG_OPD_IMM) {
			constant = value->u.imm;
			if (ext == IR_EXT_ZERO)
				constant = (int64_t)((uint64_t)constant & (((uint64_t)1 << (size * 8)) - 1));

			x64_move_constant(isel, part->reg, (uint64_t)constant, 4);
			return;
		}

		if (ext == IR_EXT_SIGN)
			x64_emit2(isel, X64_MOVSX, cg_opd_reg(part->reg, 4), *value);
		else
			x64_emit2(isel, X64_MOVZX, cg_opd_reg(part->reg, 4), *value);

		return;
	}

	/* Any other integer is moved as it is. */
	if (value->kind == CG_OPD_IMM) {
		x64_move_constant(isel, part->reg, (uint64_t)value->u.imm, size);
		return;
	}

	x64_emit2(isel, X64_MOV, cg_opd_reg(part->reg, size), *value);
}

/* Takes the result of a call from the registers or the x87 stack it comes back in. */
static void
x64_take_call_result(
	struct x64_isel *isel,
	const struct x64_call_request *request,
	const struct x64_call_layout *layout)
{
	const struct x64_arg_loc *loc;
	struct cg_operand source;
	unsigned part_number;
	unsigned size;

	loc = &layout->ret;

	/* Nothing comes back from a void function. */
	if (request->ret_type == IR_VOID)
		return;

	/* An aggregate is stored where the caller wants it. */
	if (request->ret_type == IR_BLK) {
		if (loc->by_hidden_pointer)
			return;

		if (loc->in_x87) {
			x64_emit1(isel, X64_FSTP, x64_memory_at(&request->result_memory, 0, 10));
			return;
		}

		/* A long double _Complex is in st(0) and st(1); both are taken off even when nobody reads them. */
		if (loc->in_x87_pair) {
			x64_fp_complex_call_result(isel, &request->result_memory);
			return;
		}

		for (part_number = 0;
		     part_number < loc->part_count;
		     part_number++)
			x64_store_part(isel, &request->result_memory, &loc->parts[part_number], loc->parts[part_number].reg);
		return;
	}

	/* A long double is on the x87 stack; it must be taken off even when nobody uses it. */
	if (loc->in_x87) {
		if (request->result_slot >= 0)
			x64_emit1(isel, X64_FSTP, cg_opd_slot((uint32_t)request->result_slot, 0, 10));
		else
			x64_append(isel, X64_FPOP, 0);
		return;
	}

	/* A scalar is copied out of its register. */
	if (request->result == CG_REG_NONE)
		return;

	size = ir_type_size(request->ret_type);
	source = cg_opd_reg(loc->parts[0].reg, size);
	x64_copy_value(isel, request->ret_type, request->result, &source);
}

/*
 * Returns a new register holding the address of the copy of an aggregate passed by address.  A copy aligned to more
 * than the 16 bytes the frame keeps has the alignment less 16 bytes more room, and its address is rounded up.
 */
static cg_reg
x64_copy_address(
	struct x64_isel *isel,
	uint32_t slot,
	unsigned align)
{
	cg_reg address;

	address = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_LEA, cg_opd_reg(address, 8), cg_opd_slot(slot, 0, 8));
	if (align > 16) {
		x64_emit2(isel, X64_ADD, cg_opd_reg(address, 8), cg_opd_imm((int64_t)align - 1, 8));
		x64_emit2(isel, X64_AND, cg_opd_reg(address, 8), cg_opd_imm(-(int64_t)align, 8));
	}

	/* Succeeded: the register of the address. */
	return address;
}

/* Lowers one call: arguments, the call instruction and the result. */
static void
x64_emit_call(
	struct x64_isel *isel,
	const struct x64_call_request *request)
{
	struct x64_call_layout layout;
	struct cg_inst *call;
	struct cg_operand copy;
	struct cg_operand vector_register;
	const struct x64_arg_loc *loc;
	int64_t *copy_slots;
	cg_reg hidden_address;
	cg_reg address;
	cg_reg saved_stack;
	unsigned number;
	unsigned passes_al;
	unsigned align;
	uint64_t packed;

	/* Places the arguments and the result by the calling convention. */
	copy_slots = NULL;
	if (request->ms_abi)
		x64_layout_call_ms(request->arg_count, request->types, request->aggs, request->fixed_count, request->ret_type, request->ret_agg, isel->arena, &layout);
	else
		x64_layout_call(request->arg_count, request->types, request->aggs, request->ret_type, request->ret_agg, isel->arena, &layout);

	if (layout.stack_bytes > isel->max_call_stack)
		isel->max_call_stack = layout.stack_bytes;

	/*
	 * An aggregate passed by address is copied into a slot of the frame first, since the copy may call memcpy.  The
	 * callee may rely on the alignment of the type (abi_align, which a typedef that lowers the object's alignment does
	 * not lower), so a copy aligned to more than 16 bytes gets room to round up.
	 */
	if (request->ms_abi) {
		copy_slots = zc_arena_alloc(isel->arena, ((size_t)request->arg_count + 1) * sizeof(int64_t), sizeof(int64_t));
		for (number = 0;
		     number < request->arg_count;
		     number++) {
			copy_slots[number] = -1;
			if (!layout.args[number].by_reference)
				continue;

			align = request->aggs[number]->abi_align;
			copy_slots[number] = (int64_t)cg_slot_new(isel->out, (unsigned)request->aggs[number]->size + (align > 16 ? align - 16 : 0), 16);
			copy = cg_opd_slot((uint32_t)copy_slots[number], 0, 8);
			if (align > 16)
				copy = cg_opd_mem(x64_copy_address(isel, (uint32_t)copy_slots[number], align), CG_REG_NONE, 1, 0, 8);
			x64_copy_memory(isel, &copy, &request->values[number], request->aggs[number]->size);
		}
	}

	/* The address of a result in memory is made before the argument registers are busy. */
	hidden_address = CG_REG_NONE;
	if (layout.ret.by_hidden_pointer)
		hidden_address = x64_memory_address(isel, &request->result_memory);

	/*
	 * rsp is only kept a multiple of 16; a stack argument aligned to more needs rsp rounded down to its alignment for
	 * the call.  The arguments still end inside the outgoing area, and rsp takes its value back after the call.
	 */
	saved_stack = CG_REG_NONE;
	if (layout.stack_align > 16) {
		saved_stack = x64_new_register(isel, X64_CLASS_GPR);
		x64_emit2(isel, X64_MOV, cg_opd_reg(saved_stack, 8), cg_opd_reg(X64_RSP, 8));
		x64_emit2(isel, X64_AND, cg_opd_reg(X64_RSP, 8), cg_opd_imm(-(int64_t)layout.stack_align, 8));
		isel->out->needs_frame_pointer = 1;
	}

	/* The arguments on the stack are stored first. */
	for (number = 0;
	     number < request->arg_count;
	     number++) {
		loc = &layout.args[number];
		if (!loc->on_stack)
			continue;

		if (loc->by_reference) {
			/* The address of the copy takes the 8 bytes of its slot. */
			address = x64_copy_address(isel, (uint32_t)copy_slots[number], request->aggs[number]->abi_align);
			x64_emit2(isel, X64_MOV, cg_opd_mem(X64_RSP, CG_REG_NONE, 1, (int64_t)loc->stack_offset, 8), cg_opd_reg(address, 8));
		} else {
			x64_store_stack_argument(isel, request, number, loc);
		}
	}

	/* The result's address is the first argument, in rdi, or in rcx in the Microsoft convention. */
	if (hidden_address != CG_REG_NONE)
		x64_emit2(isel, X64_MOV, cg_opd_reg(request->ms_abi ? X64_RCX : X64_RDI, 8), cg_opd_reg(hidden_address, 8));

	/* Then the arguments in registers. */
	for (number = 0;
	     number < request->arg_count;
	     number++) {
		loc = &layout.args[number];
		if (loc->on_stack)
			continue;

		if (loc->by_reference && request->aggs[number]->abi_align > 16) {
			address = x64_copy_address(isel, (uint32_t)copy_slots[number], request->aggs[number]->abi_align);
			x64_emit2(isel, X64_MOV, cg_opd_reg(loc->parts[0].reg, 8), cg_opd_reg(address, 8));
			continue;
		}

		if (loc->by_reference) {
			x64_emit2(isel, X64_LEA, cg_opd_reg(loc->parts[0].reg, 8), cg_opd_slot((uint32_t)copy_slots[number], 0, 8));
			continue;
		}

		x64_place_register_argument(isel, request, number, loc);

		/* A floating value of a variadic call is also in the integer register of its slot. */
		if (request->ms_abi && loc->part_count == 2) {
			vector_register = cg_opd_reg(loc->parts[0].reg, 8);
			x64_emit2(isel, X64_MOVQ_TO_GPR, cg_opd_reg(loc->parts[1].reg, 8), vector_register);
		}
	}

	/* A variadic callee is told in al how many XMM registers hold arguments. */
	passes_al = 0;
	if (request->pass_al && !request->ms_abi) {
		passes_al = 1;
		x64_move_constant(isel, X64_RAX, layout.sse_used, 4);
	}

	/* The call reads the argument registers named in its packed operand. */
	packed = (uint64_t)layout.gp_used;
	packed |= (uint64_t)layout.sse_used << 4;
	packed |= (uint64_t)passes_al << 8;
	if (request->ms_abi) {
		packed = (uint64_t)layout.gp_mask;
		packed |= (uint64_t)layout.sse_mask << 4;
		packed |= (uint64_t)1 << X64_CALL_MS_BIT;
	}

	packed |= layout.stack_bytes << 16;
	call = x64_append(isel, X64_CALL, 2);
	call->op[0] = request->callee;
	call->op[1] = cg_opd_imm((int64_t)packed, 8);
	isel->out->has_calls = 1;

	/* A stack pointer rounded down for the call returns to where it was. */
	if (saved_stack != CG_REG_NONE)
		x64_emit2(isel, X64_MOV, cg_opd_reg(X64_RSP, 8), cg_opd_reg(saved_stack, 8));

	/* Takes the result from where it comes back. */
	x64_take_call_result(isel, request, &layout);
}

/* Lowers a call by the calling convention. */
static void
x64_lower_call(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_call *call;
	const struct ir_call_arg *arg;
	struct x64_call_request request;
	enum ir_type *types;
	enum ir_ext *exts;
	const struct ir_agg **aggs;
	struct cg_operand *values;
	unsigned count;
	unsigned number;

	call = inst->call;
	count = call->arg_count;

	/* The arrays the common lowering reads, one entry per argument. */
	types = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(enum ir_type), sizeof(enum ir_type));
	exts = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(enum ir_ext), sizeof(enum ir_ext));
	aggs = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(const struct ir_agg *), sizeof(const struct ir_agg *));
	values = zc_arena_alloc(isel->arena, ((size_t)count + 1) * sizeof(struct cg_operand), sizeof(void *));

	/* Evaluates every argument before any register is set, so that no computation sits among the register moves. */
	for (number = 0;
	     number < count;
	     number++) {
		arg = &call->args[number];
		types[number] = arg->type;
		exts[number] = arg->ext;
		aggs[number] = arg->agg;
		if (arg->type == IR_BLK)
			values[number] = x64_address(isel, &arg->value, 0, (unsigned)arg->agg->size);
		else if (arg->type == IR_F80)
			values[number] = cg_opd_slot((uint32_t)isel->f80_slot[arg->value.u.vreg], 0, 10);
		else
			values[number] = x64_value(isel, &arg->value, arg->type);
	}

	/* Describes the call. */
	memset(&request, 0, sizeof(request));
	if (call->callee.kind == IR_OPD_GLOBAL)
		request.callee = x64_call_target(isel, call->callee.u.global.symbol);
	else
		request.callee = x64_register_value(isel, &call->callee, IR_I64);

	request.pass_al = 0;
	if (call->variadic || call->unprototyped)
		request.pass_al = 1;

	/* The Microsoft convention repeats the floating arguments of the variable part in the integer registers; no prototype makes every argument variable. */
	if (call->call_conv == IR_CC_MS_X64) {
		request.ms_abi = 1;
		request.fixed_count = count;
		if (call->unprototyped)
			request.fixed_count = 0;
		else if (call->variadic)
			request.fixed_count = call->fixed_count;
	}

	request.arg_count = count;
	request.types = types;
	request.exts = exts;
	request.aggs = (const struct ir_agg *const *)aggs;
	request.values = values;
	request.ret_type = call->ret_type;
	request.ret_agg = call->ret_agg;
	request.result = CG_REG_NONE;
	request.result_slot = -1;
	request.result_memory = cg_opd_none();

	/* Says where the result goes. */
	if (call->ret_type == IR_BLK) {
		request.result_memory = x64_address(isel, &call->ret_address, 0, (unsigned)call->ret_agg->size);
	} else if (call->ret_type == IR_F80) {
		if (inst->result != 0 && isel->use_count[inst->result] != 0)
			request.result_slot = isel->f80_slot[inst->result];
	} else if (call->ret_type != IR_VOID) {
		if (inst->result != 0)
			request.result = isel->vreg_map[inst->result];
	}

	x64_emit_call(isel, &request);
}

/* Lowers a return by the calling convention. */
static void
x64_lower_return(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_agg *agg;
	const struct x64_arg_loc *loc;
	struct cg_operand value;
	struct cg_operand object;
	struct cg_operand destination;
	enum ir_type type;
	enum ir_ext ext;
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
		object = x64_address(isel, &inst->a[0], 0, 8);
		if (loc->by_hidden_pointer) {
			/* The caller's buffer gets the bytes, and rax carries its address back. */
			destination = cg_opd_mem(isel->hidden_return, CG_REG_NONE, 1, 0, 8);
			x64_copy_memory(isel, &destination, &object, agg->size);
			x64_emit2(isel, X64_MOV, cg_opd_reg(X64_RAX, 8), cg_opd_reg(isel->hidden_return, 8));
			mask = 1;
		} else if (loc->in_x87) {
			/* A struct of one long double comes back in st(0). */
			x64_emit1(isel, X64_FLD, x64_memory_at(&object, 0, 10));
		} else if (loc->in_x87_pair) {
			/* A long double _Complex comes back in st(0) and st(1). */
			x64_fp_complex_return(isel, &object);
		} else {
			/* The eightbytes go to rax, rdx, xmm0 and xmm1 by their class. */
			for (part_number = 0;
			     part_number < loc->part_count;
			     part_number++)
				x64_load_part(isel, loc->parts[part_number].reg, &loc->parts[part_number], &object);

			mask = x64_return_mask(loc);
		}
	} else if (type == IR_F80) {
		/* A long double comes back in st(0). */
		x64_emit1(isel, X64_FLD, cg_opd_slot((uint32_t)isel->f80_slot[inst->a[0].u.vreg], 0, 10));
	} else if (type == IR_F32) {
		value = x64_value(isel, &inst->a[0], type);
		x64_emit2(isel, X64_MOVSS, cg_opd_reg(X64_XMM0, 4), value);
		mask = 4;
	} else if (type == IR_F64) {
		value = x64_value(isel, &inst->a[0], type);
		x64_emit2(isel, X64_MOVSD, cg_opd_reg(X64_XMM0, 8), value);
		mask = 4;
	} else {
		/* An integer goes to rax; a narrow one is widened to 32 bits by the signedness of the C type. */
		size = ir_type_size(type);
		ext = isel->func->ret_ext;
		value = x64_value(isel, &inst->a[0], type);
		mask = 1;
		if (size < 4 && ext != IR_EXT_NONE) {
			if (value.kind == CG_OPD_IMM) {
				constant = value.u.imm;
				if (ext == IR_EXT_ZERO)
					constant = (int64_t)((uint64_t)constant & (((uint64_t)1 << (size * 8)) - 1));

				x64_move_constant(isel, X64_RAX, (uint64_t)constant, 4);
			} else if (ext == IR_EXT_SIGN) {
				x64_emit2(isel, X64_MOVSX, cg_opd_reg(X64_RAX, 4), value);
			} else {
				x64_emit2(isel, X64_MOVZX, cg_opd_reg(X64_RAX, 4), value);
			}
		} else if (value.kind == CG_OPD_IMM) {
			x64_move_constant(isel, X64_RAX, (uint64_t)value.u.imm, size);
		} else {
			x64_emit2(isel, X64_MOV, cg_opd_reg(X64_RAX, size), value);
		}
	}

	/* The return reads the registers the result is in. */
	x64_emit1(isel, X64_RET, cg_opd_imm((int64_t)mask, 4));
}

/* Lowers an unconditional or conditional branch. */
static void
x64_lower_branch(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand condition;
	uint32_t target;
	uint64_t bits;

	/* An unreachable block ends in a jump to itself, since a block needs a terminator. */
	if (inst->op == IR_UNREACHABLE) {
		if ((inst->flags & IR_FLAG_TRAP) != 0)
			x64_append(isel, X64_UD2, 0);

		x64_emit1(isel, X64_JMP, cg_opd_block(isel->current));
		return;
	}

	/* A jump goes to the block of its target. */
	if (inst->op == IR_BR) {
		x64_emit1(isel, X64_JMP, cg_opd_block(x64_ir_block(isel, inst->a[0].u.block)));
		return;
	}

	/* A branch on a constant goes one way. */
	if (inst->a[0].kind == IR_OPD_IMM) {
		bits = inst->a[0].u.imm & 0xffffffffU;
		target = inst->a[2].u.block;
		if (bits != 0)
			target = inst->a[1].u.block;

		x64_emit1(isel, X64_JMP, cg_opd_block(x64_ir_block(isel, target)));
		return;
	}

	/* A branch on a value tests it against zero and jumps to the true block when it is not. */
	condition = x64_register_value(isel, &inst->a[0], IR_I32);
	x64_emit2(isel, X64_TEST, condition, condition);
	x64_emit2(isel, X64_JCC, cg_opd_imm(X64_CC_NE, 4), cg_opd_block(x64_ir_block(isel, inst->a[1].u.block)));
	x64_emit1(isel, X64_JMP, cg_opd_block(x64_ir_block(isel, inst->a[2].u.block)));
}

/* Lowers a switch as a jump table or a compare chain. */
static void
x64_lower_switch(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	const struct ir_switch *table;
	struct cg_operand value;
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

		x64_emit1(isel, X64_JMP, cg_opd_block(x64_ir_block(isel, target)));
		return;
	}

	value = x64_register_value(isel, &inst->a[0], inst->type);

	/* Many cases that are close together are a table indexed by the value. */
	if (table->case_count >= 4) {
		span = table->cases[table->case_count - 1].value - table->cases[0].value;
		if (span < X64_JUMP_TABLE_LIMIT && span + 1 <= 3 * (uint64_t)table->case_count) {
			x64_lower_switch_table(isel, inst, value.u.reg);
			return;
		}
	}

	x64_lower_switch_chain(isel, inst, value.u.reg);
}

/* Lowers a switch as a jump table: the value is made an index, a range check sends the rest to the default. */
static void
x64_lower_switch_table(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	cg_reg value)
{
	const struct ir_switch *table;
	cg_reg index;
	cg_reg minimum;
	uint32_t table_block;
	uint64_t first;
	uint64_t span;
	uint64_t wanted;
	uint32_t target;
	unsigned size;
	unsigned work_size;
	unsigned table_number;
	unsigned case_number;
	uint64_t entry;
	int64_t signed_first;

	table = inst->switch_table;
	size = ir_type_size(inst->type);
	first = table->cases[0].value;
	span = table->cases[table->case_count - 1].value - first;

	/* The value is zero-extended to the width the table index is computed in: 32 bits unless the value is 64 bits wide. */
	index = x64_new_register(isel, X64_CLASS_GPR);
	work_size = 4;
	if (size == 8)
		work_size = 8;

	if (size == 8)
		x64_emit2(isel, X64_MOV, cg_opd_reg(index, 8), cg_opd_reg(value, 8));
	else if (size == 4)
		x64_emit2(isel, X64_ZEXT32, cg_opd_reg(index, 4), cg_opd_reg(value, 4));
	else
		x64_emit2(isel, X64_MOVZX, cg_opd_reg(index, 4), cg_opd_reg(value, size));

	/* The first case becomes index 0. */
	if (first != 0) {
		signed_first = x64_sign_extend(first, work_size);
		if (x64_immediate_fits(signed_first, work_size)) {
			x64_emit2(isel, X64_SUB, cg_opd_reg(index, work_size), cg_opd_imm(signed_first, work_size));
		} else {
			minimum = x64_new_register(isel, X64_CLASS_GPR);
			x64_emit2(isel, X64_MOVABS, cg_opd_reg(minimum, 8), cg_opd_imm(signed_first, 8));
			x64_emit2(isel, X64_SUB, cg_opd_reg(index, 8), cg_opd_reg(minimum, 8));
		}
	}

	/* An index above the last case goes to the default; the table is in a block of its own. */
	table_block = x64_new_block(isel);
	x64_emit2(isel, X64_CMP, cg_opd_reg(index, work_size), cg_opd_imm((int64_t)span, work_size));
	x64_emit2(isel, X64_JCC, cg_opd_imm(X64_CC_A, 4), cg_opd_block(x64_ir_block(isel, table->default_block)));
	x64_emit1(isel, X64_JMP, cg_opd_block(table_block));

	/* The table block jumps through the table, which has one entry for every value from the first to the last case. */
	isel->current = table_block;
	table_number = isel->jump_table_count;
	isel->jump_table_count++;
	x64_emit2(isel, X64_JMP_TABLE, cg_opd_reg(index, 8), cg_opd_imm((int64_t)table_number, 4));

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

		x64_emit1(isel, X64_JT_TARGET, cg_opd_block(x64_ir_block(isel, target)));
	}
}

/* Lowers a switch as a chain of compares, each in a block of its own, ending in a jump to the default. */
static void
x64_lower_switch_chain(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	cg_reg value)
{
	const struct ir_switch *table;
	struct cg_operand constant;
	unsigned size;
	unsigned number;
	uint32_t next_block;

	table = inst->switch_table;
	size = ir_type_size(inst->type);

	/* Compares the value with each case value in turn, at the width of the value. */
	for (number = 0;
	     number < table->case_count;
	     number++) {
		constant = cg_opd_imm(x64_sign_extend(table->cases[number].value, size), size);
		constant = x64_force_encodable(isel, constant);
		x64_emit2(isel, X64_CMP, cg_opd_reg(value, size), constant);
		x64_emit2(isel, X64_JCC, cg_opd_imm(X64_CC_E, 4), cg_opd_block(x64_ir_block(isel, table->cases[number].block)));

		/* A mismatch goes on to the next compare, which sits in a new block. */
		if (number + 1 < table->case_count) {
			next_block = x64_new_block(isel);
			x64_emit1(isel, X64_JMP, cg_opd_block(next_block));
			isel->current = next_block;
		}
	}

	/* No case matched. */
	x64_emit1(isel, X64_JMP, cg_opd_block(x64_ir_block(isel, table->default_block)));
}

/* Returns where the named stack arguments of this function end, as an offset from the first stack argument. */
static uint64_t
x64_named_stack_end(
	const struct x64_isel *isel)
{
	const struct x64_arg_loc *loc;
	uint64_t end;
	uint64_t argument_end;
	unsigned number;

	/* The unnamed arguments follow the last named one that is on the stack. */
	end = 0;
	for (number = 0;
	     number < isel->params.arg_count;
	     number++) {
		loc = &isel->params.args[number];
		if (!loc->on_stack)
			continue;

		argument_end = loc->stack_offset + loc->stack_size;
		if (argument_end > end)
			end = argument_end;
	}

	/* Succeeded: the end of the named stack arguments. */
	return end;
}

/* Lowers va_start over the register save area. */
static void
x64_lower_vastart(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand list;
	cg_reg overflow;
	cg_reg save_area;
	int64_t gp_offset;
	int64_t fp_offset;

	/* A function that does not take "..." has no save area to start. */
	if (isel->save_area_slot < 0) {
		zc_error(isel->diag, &inst->loc, "%s: va_start in a function that is not variadic", isel->out->name);
		return;
	}

	list = x64_address(isel, &inst->a[0], 0, 8);

	/* The first unnamed general argument is at the offset past the registers the named ones use. */
	gp_offset = 8 * (int64_t)isel->params.gp_used;
	fp_offset = (int64_t)X64_SAVE_AREA_SSE_OFFSET + 16 * (int64_t)isel->params.sse_used;
	if ((isel->module->features & ZC_FEAT_GENERAL_REGS_ONLY) != 0)
		fp_offset = (int64_t)X64_SAVE_AREA_SIZE;
	x64_emit2(isel, X64_MOV, x64_memory_at(&list, 0, 4), cg_opd_imm(gp_offset, 4));
	x64_emit2(isel, X64_MOV, x64_memory_at(&list, 4, 4), cg_opd_imm(fp_offset, 4));

	/* The arguments that did not fit in registers are on the stack, after the named ones. */
	overflow = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_LEA, cg_opd_reg(overflow, 8), cg_opd_mem(X64_RBP, CG_REG_NONE, 1, 16 + (int64_t)x64_named_stack_end(isel), 8));
	x64_emit2(isel, X64_MOV, x64_memory_at(&list, 8, 8), cg_opd_reg(overflow, 8));

	/* The register save area is where the entry saved the argument registers. */
	save_area = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_LEA, cg_opd_reg(save_area, 8), cg_opd_slot((uint32_t)isel->save_area_slot, 0, 8));
	x64_emit2(isel, X64_MOV, x64_memory_at(&list, 16, 8), cg_opd_reg(save_area, 8));
}

/* Reads the next argument from the overflow area on the stack and moves the area on. */
static void
x64_lower_va_overflow(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	cg_reg list,
	uint32_t merge_block)
{
	struct cg_operand list_memory;
	struct cg_operand argument;
	struct cg_operand destination;
	struct cg_operand result_slot;
	cg_reg pointer;
	unsigned size;
	unsigned align;

	list_memory = cg_opd_mem(list, CG_REG_NONE, 1, 0, 8);

	/* Takes the pointer to the next argument; one that needs more than 8-byte alignment starts at a multiple of its alignment, where the caller put it. */
	pointer = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_MOV, cg_opd_reg(pointer, 8), x64_memory_at(&list_memory, 8, 8));
	if (inst->type == IR_BLK) {
		size = (unsigned)inst->agg->size;
		align = inst->agg->abi_align;
	} else {
		size = ir_type_size(inst->type);
		align = size;
	}

	if (align > 8) {
		x64_emit2(isel, X64_ADD, cg_opd_reg(pointer, 8), cg_opd_imm((int64_t)align - 1, 8));
		x64_emit2(isel, X64_AND, cg_opd_reg(pointer, 8), cg_opd_imm(-(int64_t)align, 8));
	}

	/* Reads the argument where the pointer is. */
	argument = cg_opd_mem(pointer, CG_REG_NONE, 1, 0, size);
	if (inst->type == IR_BLK) {
		destination = x64_address(isel, &inst->a[1], 0, 8);
		x64_copy_memory(isel, &destination, &argument, size);
	} else if (inst->type == IR_F80) {
		result_slot = cg_opd_slot((uint32_t)isel->f80_slot[inst->result], 0, 10);
		argument.size = 10;
		x64_copy_memory(isel, &result_slot, &argument, 10);
	} else {
		x64_copy_value(isel, inst->type, isel->vreg_map[inst->result], &argument);
	}

	/* Moves the overflow area past the argument, a multiple of 8 bytes. */
	x64_emit2(isel, X64_ADD, cg_opd_reg(pointer, 8), cg_opd_imm((int64_t)cg_align_up(size, 8), 8));
	x64_emit2(isel, X64_MOV, x64_memory_at(&list_memory, 8, 8), cg_opd_reg(pointer, 8));

	/* The path that took the argument from the registers joins here. */
	if (merge_block != 0xffffffffU)
		x64_emit1(isel, X64_JMP, cg_opd_block(merge_block));
}

/* Reads the next argument from the register save area and advances the offsets of the registers it used. */
static void
x64_lower_va_registers(
	struct x64_isel *isel,
	const struct ir_inst *inst,
	cg_reg list,
	const struct x64_classification *classification,
	uint32_t merge_block)
{
	struct cg_operand list_memory;
	struct cg_operand source;
	struct cg_operand destination;
	struct cg_operand piece_destination;
	cg_reg save_area;
	cg_reg general_address;
	cg_reg sse_address;
	unsigned general_count;
	unsigned sse_count;
	unsigned general_next;
	unsigned sse_next;
	unsigned number;
	unsigned size;
	uint64_t agg_size;
	uint64_t piece_size;

	list_memory = cg_opd_mem(list, CG_REG_NONE, 1, 0, 8);

	/* Counts the registers of each kind the argument takes. */
	general_count = 0;
	sse_count = 0;
	for (number = 0;
	     number < classification->eightbyte_count;
	     number++) {
		if (classification->classes[number] == X64_CLASS_INTEGER)
			general_count++;
		else if (classification->classes[number] == X64_CLASS_SSE)
			sse_count++;
	}

	/* The addresses of the next general and the next SSE register in the save area. */
	save_area = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_MOV, cg_opd_reg(save_area, 8), x64_memory_at(&list_memory, 16, 8));
	general_address = CG_REG_NONE;
	sse_address = CG_REG_NONE;
	if (general_count > 0) {
		general_address = x64_new_register(isel, X64_CLASS_GPR);
		x64_emit2(isel, X64_MOV, cg_opd_reg(general_address, 4), x64_memory_at(&list_memory, 0, 4));
		x64_emit2(isel, X64_ADD, cg_opd_reg(general_address, 8), cg_opd_reg(save_area, 8));
	}

	if (sse_count > 0) {
		sse_address = x64_new_register(isel, X64_CLASS_GPR);
		x64_emit2(isel, X64_MOV, cg_opd_reg(sse_address, 4), x64_memory_at(&list_memory, 4, 4));
		x64_emit2(isel, X64_ADD, cg_opd_reg(sse_address, 8), cg_opd_reg(save_area, 8));
	}

	/* A scalar is one load from its register's place. */
	if (inst->type != IR_BLK) {
		size = ir_type_size(inst->type);
		if (general_count > 0)
			source = cg_opd_mem(general_address, CG_REG_NONE, 1, 0, size);
		else
			source = cg_opd_mem(sse_address, CG_REG_NONE, 1, 0, size);

		x64_copy_value(isel, inst->type, isel->vreg_map[inst->result], &source);
	} else {
		/* An aggregate is copied eightbyte by eightbyte, each from the register of its class. */
		agg_size = inst->agg->size;
		destination = x64_address(isel, &inst->a[1], 0, 8);
		general_next = 0;
		sse_next = 0;
		for (number = 0;
		     number < classification->eightbyte_count;
		     number++) {
			piece_size = agg_size - 8 * (uint64_t)number;
			if (piece_size > 8)
				piece_size = 8;

			if (classification->classes[number] == X64_CLASS_INTEGER) {
				source = cg_opd_mem(general_address, CG_REG_NONE, 1, 8 * (int64_t)general_next, 8);
				general_next++;
			} else if (classification->classes[number] == X64_CLASS_SSE) {
				source = cg_opd_mem(sse_address, CG_REG_NONE, 1, 16 * (int64_t)sse_next, 8);
				sse_next++;
			} else {
				continue;
			}

			piece_destination = x64_memory_at(&destination, 8 * (int64_t)number, 8);
			x64_copy_memory(isel, &piece_destination, &source, piece_size);
		}
	}

	/* The registers the argument used are taken: the offsets move past them. */
	if (general_count > 0)
		x64_emit2(isel, X64_ADD, x64_memory_at(&list_memory, 0, 4), cg_opd_imm(8 * (int64_t)general_count, 4));

	if (sse_count > 0)
		x64_emit2(isel, X64_ADD, x64_memory_at(&list_memory, 4, 4), cg_opd_imm(16 * (int64_t)sse_count, 4));

	/* Joins the path that took the argument from the stack. */
	x64_emit1(isel, X64_JMP, cg_opd_block(merge_block));
}

/* Lowers va_arg from the register save area or the overflow area. */
static void
x64_lower_vaarg(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct x64_classification classification;
	struct cg_operand list_memory;
	cg_reg list;
	cg_reg offset_reg;
	uint32_t overflow_block;
	uint32_t registers_block;
	uint32_t merge_block;
	uint32_t sse_check_block;
	uint32_t next_block;
	unsigned general_count;
	unsigned sse_count;
	unsigned number;

	/* Classifies the argument the way the caller placed it. */
	if (inst->type == IR_BLK)
		x64_classify_agg(inst->agg, &classification);
	else
		x64_classify_scalar(inst->type, &classification);

	/* The address of the va_list object is held in a register through the sequence. */
	list_memory = x64_address(isel, &inst->a[0], 0, 8);
	list = x64_memory_address(isel, &list_memory);

	/* An argument that is in memory is always on the stack, so the sequence has no branch. */
	if (classification.in_memory || classification.is_x87 || classification.is_complex_x87) {
		x64_lower_va_overflow(isel, inst, list, 0xffffffffU);
		return;
	}

	/* Counts the registers of each kind the argument needs. */
	general_count = 0;
	sse_count = 0;
	for (number = 0;
	     number < classification.eightbyte_count;
	     number++) {
		if (classification.classes[number] == X64_CLASS_INTEGER)
			general_count++;
		else if (classification.classes[number] == X64_CLASS_SSE)
			sse_count++;
	}

	/* The paths: the registers, the stack and the join, and a block for the second check when both kinds are needed. */
	overflow_block = x64_new_block(isel);
	registers_block = x64_new_block(isel);
	merge_block = x64_new_block(isel);

	/* An argument needs its registers all free: the general offset may be at most 48 - 8n, the SSE offset at most 176 - 16n. */
	if (general_count > 0) {
		offset_reg = x64_new_register(isel, X64_CLASS_GPR);
		x64_emit2(isel, X64_MOV, cg_opd_reg(offset_reg, 4), cg_opd_mem(list, CG_REG_NONE, 1, 0, 4));
		x64_emit2(isel, X64_CMP, cg_opd_reg(offset_reg, 4), cg_opd_imm((int64_t)X64_SAVE_AREA_SSE_OFFSET - 8 * (int64_t)general_count, 4));
		next_block = registers_block;
		sse_check_block = 0;
		if (sse_count > 0) {
			sse_check_block = x64_new_block(isel);
			next_block = sse_check_block;
		}

		x64_emit2(isel, X64_JCC, cg_opd_imm(X64_CC_A, 4), cg_opd_block(overflow_block));
		x64_emit1(isel, X64_JMP, cg_opd_block(next_block));
		if (sse_count > 0)
			isel->current = sse_check_block;
	}

	if (sse_count > 0) {
		offset_reg = x64_new_register(isel, X64_CLASS_GPR);
		x64_emit2(isel, X64_MOV, cg_opd_reg(offset_reg, 4), cg_opd_mem(list, CG_REG_NONE, 1, 4, 4));
		x64_emit2(isel, X64_CMP, cg_opd_reg(offset_reg, 4), cg_opd_imm((int64_t)X64_SAVE_AREA_SIZE - 16 * (int64_t)sse_count, 4));
		x64_emit2(isel, X64_JCC, cg_opd_imm(X64_CC_A, 4), cg_opd_block(overflow_block));
		x64_emit1(isel, X64_JMP, cg_opd_block(registers_block));
	}

	/* The register path and the stack path each end by jumping to the join. */
	isel->current = registers_block;
	x64_lower_va_registers(isel, inst, list, &classification, merge_block);
	isel->current = overflow_block;
	x64_lower_va_overflow(isel, inst, list, merge_block);

	/* The instructions after the va_arg continue in the join. */
	isel->current = merge_block;
}

/* Fills the implicit-use tables of calls and returns once. */
static void
x64_init_call_tables(void)
{
	unsigned general_count;
	unsigned sse_count;
	unsigned passes_al;
	unsigned mask;
	unsigned number;
	unsigned count;

	/* The tables hold the same values whoever fills them, so one fill serves the whole run. */
	if (x64_call_tables_ready)
		return;

	/* A call reads the first general registers and XMM registers its arguments use, and rax when it passes the count of XMM registers. */
	for (general_count = 0;
	     general_count <= 6;
	     general_count++) {
		for (sse_count = 0;
		     sse_count <= 8;
		     sse_count++) {
			for (passes_al = 0;
			     passes_al <= 1;
			     passes_al++) {
				count = 0;
				for (number = 0;
				     number < general_count;
				     number++) {
					x64_call_uses[general_count][sse_count][passes_al][count] = x64_gp_argument_registers[number];
					count++;
				}

				for (number = 0;
				     number < sse_count;
				     number++) {
					x64_call_uses[general_count][sse_count][passes_al][count] = x64_sse_argument_registers[number];
					count++;
				}

				if (passes_al)
					x64_call_uses[general_count][sse_count][passes_al][count++] = X64_RAX;

				x64_call_uses[general_count][sse_count][passes_al][count] = CG_REG_NONE;
			}
		}
	}

	/* A call of the Microsoft convention reads the registers of the slots its two masks name. */
	for (general_count = 0;
	     general_count < 16;
	     general_count++) {
		for (sse_count = 0;
		     sse_count < 16;
		     sse_count++) {
			count = 0;
			for (number = 0;
			     number < 4;
			     number++) {
				if ((general_count & (1U << number)) != 0)
					x64_call_uses_ms[general_count][sse_count][count++] = x64_ms_gp_argument_registers[number];
			}

			for (number = 0;
			     number < 4;
			     number++) {
				if ((sse_count & (1U << number)) != 0)
					x64_call_uses_ms[general_count][sse_count][count++] = x64_ms_sse_argument_registers[number];
			}

			x64_call_uses_ms[general_count][sse_count][count] = CG_REG_NONE;
		}
	}

	/* A return reads the result registers its mask names. */
	for (mask = 0;
	     mask < 16;
	     mask++) {
		count = 0;
		if ((mask & 1U) != 0)
			x64_return_uses[mask][count++] = X64_RAX;

		if ((mask & 2U) != 0)
			x64_return_uses[mask][count++] = X64_RDX;

		if ((mask & 4U) != 0)
			x64_return_uses[mask][count++] = X64_XMM0;

		if ((mask & 8U) != 0)
			x64_return_uses[mask][count++] = X64_XMM1;

		x64_return_uses[mask][count] = CG_REG_NONE;
	}

	x64_call_tables_ready = 1;
}

/*
 * Lowers the save of the stack position (C99): the stack pointer is copied into the result.
 *
 * Procedure referenced: [X64] 3.2.2 "The Stack Frame" (rsp is the end of the frame).
 */
static void
x64_lower_stacksave(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	/* The position is the value of rsp, which later allocations move down. */
	x64_emit2(isel, X64_MOV, cg_opd_reg(isel->vreg_map[inst->result], 8), cg_opd_reg(X64_RSP, 8));
}

/* Lowers the restore of a stack position (C99): the stack pointer takes the saved value back. */
static void
x64_lower_stackrestore(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand position;

	/* The saved position is a register of the function (or a constant a test supplies). */
	position = x64_register_value(isel, &inst->a[0], IR_I64);
	x64_emit2(isel, X64_MOV, cg_opd_reg(X64_RSP, 8), position);
}

/* Adds a constant offset to a register that holds an address; an offset that is no 32-bit immediate goes through a register. */
static void
x64_add_offset(
	struct x64_isel *isel,
	cg_reg address,
	int64_t offset)
{
	cg_reg far_reg;
	int fits;

	/* Nothing is added for no offset. */
	if (offset == 0)
		return;

	/* An offset that fits is one add of an immediate. */
	fits = x64_immediate_fits(offset, 8);
	if (fits) {
		x64_emit2(isel, X64_ADD, cg_opd_reg(address, 8), cg_opd_imm(offset, 8));
		return;
	}

	/* Any other offset is built in a register first. */
	far_reg = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_MOVABS, cg_opd_reg(far_reg, 8), cg_opd_imm(offset, 8));
	x64_emit2(isel, X64_ADD, cg_opd_reg(address, 8), cg_opd_reg(far_reg, 8));
}

/*
 * Lowers the address of a thread-local symbol by the TLS model (C11).
 *
 * An object that may go into a shared object uses general-dynamic; an executable uses
 * local-exec for a symbol it defines and initial-exec for one it does not.  The thread
 * pointer is the word at %fs:0 (variant II, the thread pointer points to itself).
 *
 * Procedure referenced: [TLS] 4.1.6 (x86-64 general dynamic), 4.3.6 (initial exec) and
 * 4.4.6 (local exec).
 */
static void
x64_lower_tls_address(
	struct x64_isel *isel,
	cg_reg result,
	uint32_t symbol,
	int64_t offset)
{
	const struct ir_symbol *definition;
	struct cg_operand place;
	cg_reg got_offset;

	definition = ir_symbol_at(isel->module, symbol);

	/* General-dynamic: the call finds the address in rax, and the offset is added after it. */
	if (isel->module->may_be_shared) {
		x64_emit1(isel, X64_TLS_GD, cg_opd_sym(symbol + 1, 0, CG_REF_TLS_GD));
		x64_emit2(isel, X64_MOV, cg_opd_reg(result, 8), cg_opd_reg(X64_RAX, 8));
		x64_add_offset(isel, result, offset);
		return;
	}

	/* Every other model starts from the thread pointer. */
	x64_emit1(isel, X64_FS_BASE, cg_opd_reg(result, 8));

	/* Local-exec: the symbol is in this executable, so its offset from the thread pointer is a constant. */
	if (definition->defined) {
		place = cg_opd_symmem(symbol + 1, offset, CG_REF_TLS_LE, 8);
		place.u.mem.base = result;
		x64_emit2(isel, X64_LEA, cg_opd_reg(result, 8), place);
		return;
	}

	/* Initial-exec: the offset is in the symbol's GOT slot. */
	got_offset = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_MOV, cg_opd_reg(got_offset, 8), cg_opd_symmem(symbol + 1, 0, CG_REF_TLS_IE, 8));
	x64_emit2(isel, X64_ADD, cg_opd_reg(result, 8), cg_opd_reg(got_offset, 8));
	x64_add_offset(isel, result, offset);
}

/*
 * Lowers an atomic load (C11): every order is a plain load.
 *
 * Procedure referenced: [SDM3] Vol.3A 8.2.2 "Memory Ordering in P6 and More Recent Processor
 * Families" (loads are not reordered with other loads).
 */
static void
x64_lower_atomic_load(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand source;
	unsigned size;

	size = ir_type_size(inst->type);
	source = x64_address(isel, &inst->a[0], 0, size);
	x64_copy_value(isel, inst->type, isel->vreg_map[inst->result], &source);
}

/*
 * Lowers an atomic store (C11): a plain store, and for seq_cst an exchange, which
 * is locked and so orders the store with later loads.
 *
 * Procedure referenced: [SDM3] Vol.3A 8.1.2.2 "Software Controlled Bus Locking" (XCHG with a
 * memory operand asserts the lock) and 8.2.2 (a store is not reordered with other stores).
 */
static void
x64_lower_atomic_store(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand destination;
	struct cg_operand value;
	cg_reg exchanged;
	unsigned size;

	size = ir_type_size(inst->type);
	value = x64_encodable_value(isel, &inst->a[1], inst->type);
	destination = x64_address(isel, &inst->a[0], 0, size);

	/* A store that need not be ordered with later loads is a move. */
	if (inst->order != IR_ORDER_SEQ_CST) {
		x64_emit2(isel, X64_MOV, destination, value);
		return;
	}

	/* A sequentially consistent store exchanges the value into memory. */
	exchanged = x64_new_register(isel, X64_CLASS_GPR);
	if (value.kind == CG_OPD_IMM)
		x64_move_constant(isel, exchanged, (uint64_t)value.u.imm, size);
	else
		x64_emit2(isel, X64_MOV, cg_opd_reg(exchanged, size), value);

	x64_emit2(isel, X64_XCHG, cg_opd_reg(exchanged, size), destination);
}

/*
 * Lowers an atomic read-modify-write (C11).
 *
 * Exchange, add and subtract are one locked instruction; and, or and xor are one locked
 * instruction when nobody reads the old value, and otherwise a compare-and-exchange loop.
 *
 * Procedure referenced: [SDM2] Vol.2 XCHG, XADD, CMPXCHG and the LOCK prefix pages; [SDM3]
 * Vol.3A 8.1.2 "Bus Locking".
 */
static void
x64_lower_atomic_rmw(
	struct x64_isel *isel,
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
	int unused;

	size = ir_type_size(inst->type);

	/* The result register holds the old value; nobody reads it when it has no use. */
	old_value = isel->vreg_map[inst->result];
	unused = 0;
	if (isel->use_count[inst->result] == 0)
		unused = 1;

	value = x64_encodable_value(isel, &inst->a[1], inst->type);
	memory = x64_address(isel, &inst->a[0], 0, size);

	/* Exchange, add and subtract put the operand in a register and swap or add it into memory. */
	if (inst->rmw_op == IR_RMW_XCHG || inst->rmw_op == IR_RMW_ADD || inst->rmw_op == IR_RMW_SUB) {
		/* A result that is also the register of the address cannot be written before the memory is reached: a new register takes its place. */
		work = old_value;
		if (memory.u.mem.base == old_value || memory.u.mem.index == old_value)
			work = x64_new_register(isel, X64_CLASS_GPR);

		if (value.kind == CG_OPD_IMM)
			x64_move_constant(isel, work, (uint64_t)value.u.imm, size);
		else
			x64_emit2(isel, X64_MOV, cg_opd_reg(work, size), value);

		if (inst->rmw_op == IR_RMW_SUB)
			x64_emit1(isel, X64_NEG, cg_opd_reg(work, size));

		if (inst->rmw_op == IR_RMW_XCHG)
			x64_emit2(isel, X64_XCHG, cg_opd_reg(work, size), memory);
		else
			x64_emit2(isel, X64_LOCK_XADD, cg_opd_reg(work, size), memory);

		if (work != old_value)
			x64_emit2(isel, X64_MOV, cg_opd_reg(old_value, size), cg_opd_reg(work, size));

		return;
	}

	/* The bit operations pick their instructions. */
	if (inst->rmw_op == IR_RMW_AND)
		opcode = X64_AND;
	else if (inst->rmw_op == IR_RMW_OR)
		opcode = X64_OR;
	else
		opcode = X64_XOR;

	/* Nobody reads the old value: one locked instruction on memory. */
	if (unused) {
		if (opcode == X64_AND)
			x64_emit2(isel, X64_LOCK_AND, memory, value);
		else if (opcode == X64_OR)
			x64_emit2(isel, X64_LOCK_OR, memory, value);
		else
			x64_emit2(isel, X64_LOCK_XOR, memory, value);

		return;
	}

	/* The old value is read: try the new value against the last value seen until memory still holds it. */
	loop_block = x64_new_block(isel);
	done_block = x64_new_block(isel);
	x64_emit2(isel, X64_MOV, cg_opd_reg(X64_RAX, size), memory);
	x64_emit1(isel, X64_JMP, cg_opd_block(loop_block));
	isel->current = loop_block;
	attempt = x64_new_register(isel, X64_CLASS_GPR);
	x64_emit2(isel, X64_MOV, cg_opd_reg(attempt, size), cg_opd_reg(X64_RAX, size));
	x64_emit2(isel, opcode, cg_opd_reg(attempt, size), value);
	x64_emit3(isel, X64_LOCK_CMPXCHG, cg_opd_reg(X64_RAX, size), cg_opd_reg(attempt, size), memory);
	x64_emit2(isel, X64_JCC, cg_opd_imm(X64_CC_NE, 4), cg_opd_block(loop_block));
	x64_emit1(isel, X64_JMP, cg_opd_block(done_block));
	isel->current = done_block;
	x64_emit2(isel, X64_MOV, cg_opd_reg(old_value, size), cg_opd_reg(X64_RAX, size));
}

/*
 * Lowers a compare-and-exchange (C11).
 *
 * The expected value is read into rax; a locked compare-and-exchange stores the desired
 * value when memory holds it, and otherwise leaves the value it found in rax, which is
 * written back to the expected object.  The result is 1 on success, else 0.
 *
 * Procedure referenced: [SDM2] Vol.2 CMPXCHG page (rax compared with the destination; ZF set
 * and the source stored on equal, ZF clear and the destination loaded into rax on unequal).
 */
static void
x64_lower_cmpxchg(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	struct cg_operand object;
	struct cg_operand expected;
	struct cg_operand desired;
	cg_reg flag;
	uint32_t failed_block;
	uint32_t done_block;
	unsigned size;

	size = ir_type_size(inst->type);
	object = x64_address(isel, &inst->a[0], 0, size);
	expected = x64_address(isel, &inst->a[1], 0, size);
	desired = x64_register_value(isel, &inst->a[2], inst->type);
	failed_block = x64_new_block(isel);
	done_block = x64_new_block(isel);
	flag = x64_new_register(isel, X64_CLASS_GPR);

	x64_emit2(isel, X64_MOV, cg_opd_reg(X64_RAX, size), expected);
	x64_emit3(isel, X64_LOCK_CMPXCHG, cg_opd_reg(X64_RAX, size), desired, object);
	x64_emit2(isel, X64_SETCC, cg_opd_reg(flag, 1), cg_opd_imm(X64_CC_E, 4));
	x64_emit2(isel, X64_JCC, cg_opd_imm(X64_CC_E, 4), cg_opd_block(done_block));
	x64_emit1(isel, X64_JMP, cg_opd_block(failed_block));

	/* A failed exchange tells the caller what memory held. */
	isel->current = failed_block;
	x64_emit2(isel, X64_MOV, expected, cg_opd_reg(X64_RAX, size));
	x64_emit1(isel, X64_JMP, cg_opd_block(done_block));

	/* The result is the flag as a 32-bit value. */
	isel->current = done_block;
	x64_emit2(isel, X64_MOVZX, cg_opd_reg(isel->vreg_map[inst->result], 4), cg_opd_reg(flag, 1));
}

/*
 * Lowers a fence (C11): only a sequentially consistent thread fence emits an instruction.
 *
 * Procedure referenced: [SDM3] Vol.3A 8.2.2 (only a store followed by a load of another
 * location is reordered, and MFENCE orders it); a signal fence only orders the compiler.
 */
static void
x64_lower_fence(
	struct x64_isel *isel,
	const struct ir_inst *inst)
{
	/* A signal fence and every weaker order need no instruction: the code is emitted in the IR order. */
	if ((inst->flags & IR_FLAG_SIGNAL_FENCE) != 0 || inst->order != IR_ORDER_SEQ_CST)
		return;

	x64_append(isel, X64_MFENCE, 0);
}

/*
 * Returns the register a constraint letter names (a, b, c, d, S and D are
 * rax, rbx, rcx, rdx, rsi and rdi), or CG_REG_NONE for any other letter.
 *
 * Values referenced: GCC 14 manual, gcc.gnu.org/onlinedocs/gcc-14.2.0/gcc/
 * Machine-Constraints.html (the public user documentation, not code), x86 family (a, b, c, d, S and D name rax,
 * rbx, rcx, rdx, rsi and rdi; x is an SSE register).  The choice of the
 * other registers is this compiler's own (the allocation order).
 */
static cg_reg
x64_asm_fixed_register(
	char letter)
{
	cg_reg reg;

	/* Each of the six letters names one register. */
	switch (letter) {
	case 'a':
		reg = X64_RAX;
		break;
	case 'b':
		reg = X64_RBX;
		break;
	case 'c':
		reg = X64_RCX;
		break;
	case 'd':
		reg = X64_RDX;
		break;
	case 'S':
		reg = X64_RSI;
		break;
	case 'D':
		reg = X64_RDI;
		break;
	default:
		reg = CG_REG_NONE;
		break;
	}

	/* Succeeded: the register, or none. */
	return reg;
}

/* Returns the register a clobber name stands for (the 64-bit name of a general register, or an xmm name), or CG_REG_NONE. */
static cg_reg
x64_asm_clobber_register(
	const char *name)
{
	cg_reg reg;

	/* The general registers are compared by their 64-bit names. */
	for (reg = X64_RAX;
	     reg <= X64_R15;
	     reg++) {
		if (strcmp(name, x64_register_name(reg, 8)) == 0)
			return reg;
	}

	/* The vector registers have one name whatever the size. */
	for (reg = X64_XMM0;
	     reg <= X64_XMM15;
	     reg++) {
		if (strcmp(name, x64_register_name(reg, 16)) == 0)
			return reg;
	}

	/* Succeeded: the name is no register. */
	return CG_REG_NONE;
}

/* Returns the first register of an allocation table that is not in the set avoid (one bit per register), or CG_REG_NONE. */
static cg_reg
x64_asm_first_free(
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
x64_asm_list_has(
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
x64_asm_add(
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

/* Tells whether the template of an extended statement writes operand number with the modifier h: 1 or 0. */
static int
x64_asm_high_byte_of(
	const char *text,
	unsigned number)
{
	size_t position;
	unsigned long value;
	char modifier;

	/* Walks the text; a percent sign starts a reference to an operand. */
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
		if (text[position] == 'k' || text[position] == 'q' || text[position] == 'w' || text[position] == 'b' || text[position] == 'h' || text[position] == 'c') {
			modifier = text[position];
			position++;
		}

		value = 0;
		while (text[position] >= '0' && text[position] <= '9') {
			value = value * 10 + (unsigned long)(text[position] - '0');
			position++;
		}

		/* This reference writes the high byte of the operand. */
		if (modifier == 'h' && value == number)
			return 1;
	}

	/* Succeeded: no high byte of the operand is written. */
	return 0;
}

/*
 * Tells whether the register of operand number has to have a high byte: its
 * letter is Q, or the template writes it, or an input matching it, with the
 * modifier h.  1 or 0.
 *
 * Values referenced: GCC 14 manual, gcc.gnu.org/onlinedocs/gcc-14.2.0/gcc/
 * Machine-Constraints.html (the public user documentation, not code), x86
 * family (Q: any register accessible as rh: a, b, c, and d).
 */
static int
x64_asm_needs_high(
	const struct ir_asm *description,
	unsigned number)
{
	unsigned other;
	int written;

	/* A basic statement has no modifiers, and a memory operand is written by its address. */
	if ((description->flags & IR_ASM_BASIC) != 0 || description->operands[number].letter == 'm')
		return 0;

	/* The letter Q asks for such a register whatever the template writes. */
	if (description->operands[number].letter == 'Q')
		return 1;

	/* The template may write the operand itself with %h. */
	written = x64_asm_high_byte_of(description->text, number);
	if (written != 0)
		return 1;

	/* An input that matches the operand is in its register; only the operands 0 to 9 can be matched. */
	if (number > 9)
		return 0;

	for (other = description->output_count;
	     other < description->operand_count;
	     other++) {
		/* An input that matches another output, or none, is in another register. */
		if (description->operands[other].letter != (char)('0' + number))
			continue;

		/* The template may write the matching input with %h. */
		written = x64_asm_high_byte_of(description->text, other);
		if (written != 0)
			return 1;
	}

	/* Succeeded: no high byte is asked for. */
	return 0;
}

/*
 * Chooses the physical register of every operand of an inline assembly
 * statement into place, in the order the design fixes: the registers of
 * the clobbers and the lettered operands are taken first, then the operands
 * of the letter Q and those whose high byte the template writes take one of
 * the four registers that have one, then the outputs, the matching inputs and
 * the other inputs take the first allocatable register that no operand and no
 * clobber uses.  Returns 0, or -1 after a diagnostic: no register is left, or
 * a high byte is asked of a register that has none.
 */
static int
x64_asm_choose_registers(
	struct x64_isel *isel,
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
	int needs_high;
	int has_high;

	description = inst->inline_asm;

	/* The registers the statement destroys. */
	clobber_set = 0;
	for (number = 0;
	     number < description->clobber_count;
	     number++) {
		reg = x64_asm_clobber_register(description->clobbers[number]);
		if (reg == CG_REG_NONE)
			zc_internal_error(__FILE__, __LINE__, "asm clobber that names no register");

		clobber_set |= (uint64_t)1 << reg;
	}

	/* The operands whose letter names a register. */
	output_set = 0;
	input_set = 0;
	for (number = 0;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		place[number] = x64_asm_fixed_register(operand->letter);
		if (operand->reg != NULL) {
			reg = x64_asm_clobber_register(operand->reg);
			if (reg == CG_REG_NONE)
				zc_internal_error(__FILE__, __LINE__, "asm operand in a register that names no register");

			/* The spill reloads of the other inputs would overwrite it. */
			if (x64_asm_list_has(x64_gpr_scratch, reg) || x64_asm_list_has(x64_xmm_scratch, reg)) {
				zc_error(isel->diag, &inst->loc, "%s: register variable in %s, which this compiler keeps for spill code, is not supported", isel->out->name, operand->reg);
				return -1;
			}

			place[number] = reg;
		}

		if (place[number] == CG_REG_NONE)
			continue;

		if (number < description->output_count)
			output_set |= (uint64_t)1 << place[number];
		else
			input_set |= (uint64_t)1 << place[number];
	}

	/* The operands of the letter Q and those written with %h choose before the others, which could take all four registers that have a high byte. */
	chosen_set = 0;
	for (number = 0;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->letter != 'r' && operand->letter != 'Q')
			continue;

		if (place[number] != CG_REG_NONE)
			continue;

		needs_high = x64_asm_needs_high(description, number);
		if (needs_high == 0)
			continue;

		reg = x64_asm_first_free(x64_gpr_high_byte, clobber_set | output_set | input_set | chosen_set);
		if (reg == CG_REG_NONE) {
			zc_error(isel->diag, &inst->loc, "%s: no register is left for asm operand %u", isel->out->name, number);
			return -1;
		}

		place[number] = reg;
		chosen_set |= (uint64_t)1 << reg;
	}

	/* The outputs that may be in any register take one that nothing else is using. */
	for (number = 0;
	     number < description->output_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->letter != 'r' && operand->letter != 'x')
			continue;

		if (place[number] != CG_REG_NONE)
			continue;

		table = x64_gpr_allocatable;
		if (operand->letter == 'x')
			table = x64_xmm_allocatable;

		reg = x64_asm_first_free(table, clobber_set | output_set | input_set | chosen_set);
		if (reg == CG_REG_NONE) {
			zc_error(isel->diag, &inst->loc, "%s: no register is left for asm operand %u", isel->out->name, number);
			return -1;
		}

		place[number] = reg;
		output_set |= (uint64_t)1 << reg;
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

	/* The other inputs and the memory operands take a register that no output, no fixed or matching input and no clobber uses. */
	for (number = 0;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		if (place[number] != CG_REG_NONE)
			continue;

		if (operand->letter != 'r' && operand->letter != 'x' && operand->letter != 'm')
			continue;

		table = x64_gpr_allocatable;
		if (operand->letter == 'x')
			table = x64_xmm_allocatable;

		reg = x64_asm_first_free(table, clobber_set | output_set | input_set | chosen_set);
		if (reg == CG_REG_NONE) {
			zc_error(isel->diag, &inst->loc, "%s: no register is left for asm operand %u", isel->out->name, number);
			return -1;
		}

		place[number] = reg;
		chosen_set |= (uint64_t)1 << reg;
	}

	/* A letter or a register variable may have named a register without a high byte. */
	for (number = 0;
	     number < description->operand_count;
	     number++) {
		if (place[number] == CG_REG_NONE)
			continue;

		needs_high = x64_asm_needs_high(description, number);
		has_high = x64_asm_list_has(x64_gpr_high_byte, place[number]);
		if (needs_high == 0 || has_high != 0)
			continue;

		/* Only a register variable puts an operand of the letter Q elsewhere. */
		if (description->operands[number].letter == 'Q') {
			zc_error(isel->diag, &inst->loc, "%s: asm operand %u is in %s, but its constraint Q asks for rax, rbx, rcx or rdx", isel->out->name, number, x64_register_name(place[number], 8));
			return -1;
		}

		zc_error(isel->diag, &inst->loc, "%s: asm operand %u is written with the modifier h, but %s has no high byte", isel->out->name, number, x64_register_name(place[number], 8));
		return -1;
	}

	/* Succeeded: every operand that needs a register has one. */
	return 0;
}

/*
 * Lowers an inline assembly statement: the inputs are put into their
 * registers, one X64_ASM instruction stands for the text, and the outputs
 * are stored from their registers.  Like a call, the values are all
 * evaluated before any fixed register is written.
 */
static void
x64_lower_asm(
	struct x64_isel *isel,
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
	uint64_t clobber_set;
	cg_reg reg;
	unsigned size;
	unsigned number;
	int status;

	description = inst->inline_asm;

	/* Decides every register first, so that nothing is written when none is left. */
	status = x64_asm_choose_registers(isel, inst, place);
	if (status != 0)
		return;

	/* Evaluates every input, and the address of every memory output, before a fixed register is written. */
	for (number = 0;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		values[number] = cg_opd_none();

		if (operand->letter == 'i' || operand->letter == 'n')
			continue;

		if (operand->letter == 'm') {
			values[number] = x64_value(isel, &operand->value, IR_I64);
			continue;
		}

		if (number < description->output_count)
			continue;

		if (operand->value.kind == IR_OPD_IMM)
			continue;

		values[number] = x64_value(isel, &operand->value, operand->type);
	}

	/* Puts the inputs in their registers, then the addresses of the memory outputs. */
	for (number = description->output_count;
	     number < description->operand_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->letter == 'i' || operand->letter == 'n')
			continue;

		if (operand->letter == 'm') {
			x64_emit2(isel, X64_MOV, cg_opd_reg(place[number], 8), values[number]);
			continue;
		}

		if (operand->value.kind == IR_OPD_IMM) {
			x64_move_constant(isel, place[number], operand->value.u.imm, ir_type_size(operand->type));
			continue;
		}

		x64_copy_value(isel, operand->type, place[number], &values[number]);
	}

	for (number = 0;
	     number < description->output_count;
	     number++) {
		if (description->operands[number].letter == 'm')
			x64_emit2(isel, X64_MOV, cg_opd_reg(place[number], 8), values[number]);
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
			placed[number].size = 8;
		} else if (operand->letter == 'i' || operand->letter == 'n') {
			placed[number].kind = CG_ASM_IMM;
			placed[number].imm = x64_sign_extend(operand->value.u.imm, size);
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
			x64_asm_add(result->uses, placed[number].reg);
		else if (placed[number].kind == CG_ASM_REG && number >= description->output_count)
			x64_asm_add(result->uses, placed[number].reg);
	}

	/* What it writes: the registers of the outputs. */
	for (number = 0;
	     number < description->output_count;
	     number++) {
		if (placed[number].kind == CG_ASM_REG)
			x64_asm_add(result->defs, placed[number].reg);
	}

	/* What it destroys, by register number. */
	clobber_set = 0;
	for (number = 0;
	     number < description->clobber_count;
	     number++)
		clobber_set |= (uint64_t)1 << x64_asm_clobber_register(description->clobbers[number]);

	for (reg = X64_RAX;
	     reg <= X64_XMM15;
	     reg++) {
		if (((clobber_set >> reg) & 1U) != 0)
			x64_asm_add(result->clobbers, reg);
	}

	machine = x64_append(isel, X64_ASM, 0);
	machine->inline_asm = result;

	/* The outputs are stored from their registers. */
	for (number = 0;
	     number < description->output_count;
	     number++) {
		operand = &description->operands[number];
		if (operand->letter == 'm')
			continue;

		size = ir_type_size(operand->type);
		destination = x64_address(isel, &operand->value, 0, size);
		if (operand->type == IR_F32)
			x64_emit2(isel, X64_MOVSS, destination, cg_opd_reg(place[number], 4));
		else if (operand->type == IR_F64)
			x64_emit2(isel, X64_MOVSD, destination, cg_opd_reg(place[number], 8));
		else
			x64_emit2(isel, X64_MOV, destination, cg_opd_reg(place[number], size));
	}

	/* Allocation does not count a fixed register as used, so the callee-saved registers the statement writes or destroys are recorded here for the prologue. */
	for (reg = X64_RAX;
	     reg <= X64_R15;
	     reg++) {
		if (((x64_classes[X64_CLASS_GPR].callee_saved >> reg) & 1U) == 0)
			continue;

		if (!x64_asm_list_has(result->uses, reg) && !x64_asm_list_has(result->defs, reg) && !x64_asm_list_has(result->clobbers, reg))
			continue;

		isel->out->used_callee_saved |= (uint64_t)1 << reg;
	}
}
