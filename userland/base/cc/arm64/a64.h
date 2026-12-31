/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arm64 target: the AAPCS64 calling convention, instruction selection
 * into MIR, FP instructions for float and double and binary128 helper calls
 * for long double, the assembly text, the instruction encoder of the
 * assembler, the immediate and field helpers, and the linker relocations.
 */

#ifndef ZCC_ARM64_A64_H
#define ZCC_ARM64_A64_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"

/*
 * Physical registers in the code generator's numbering.
 *
 * X0..X30 are numbered so that the hardware register number (the Rd, Rn, Rm,
 * Rt field) is the id less A64_X0; V0..V31 so that it is the id less A64_V0.
 * X0..X30 are 1..31 and V0..V31 are 32..63, so every register that can appear in a
 * 64-bit register mask (used_callee_saved, callee_saved) has an id below 64.
 * A64_SP (64) and A64_XZR (65) both encode as 31; which one an operand means depends on
 * the instruction form (the encoder's table says which).
 */
enum a64_reg {
	A64_X0 = 1, A64_X1, A64_X2, A64_X3, A64_X4, A64_X5, A64_X6, A64_X7,
	A64_X8, A64_X9, A64_X10, A64_X11, A64_X12, A64_X13, A64_X14, A64_X15,
	A64_X16, A64_X17, A64_X18, A64_X19, A64_X20, A64_X21, A64_X22, A64_X23,
	A64_X24, A64_X25, A64_X26, A64_X27, A64_X28, A64_X29, A64_X30,
	A64_V0, A64_V1, A64_V2, A64_V3, A64_V4, A64_V5, A64_V6, A64_V7,
	A64_V8, A64_V9, A64_V10, A64_V11, A64_V12, A64_V13, A64_V14, A64_V15,
	A64_V16, A64_V17, A64_V18, A64_V19, A64_V20, A64_V21, A64_V22, A64_V23,
	A64_V24, A64_V25, A64_V26, A64_V27, A64_V28, A64_V29, A64_V30, A64_V31,
	A64_SP,			/* stack pointer (hardware number 31 in SP forms); never in a register mask */
	A64_XZR,		/* zero register (hardware number 31 in ZR forms); never in a register mask */
	A64_REG_LIMIT
};

/* Register classes (index into the cg_reg_class table). */
#define A64_CLASS_GPR	0U
#define A64_CLASS_FPR	1U

/* The register finish_frame uses to reach slots beyond an instruction's offset range; never allocated. */
#define A64_FRAME_TEMP	A64_X15

/*
 * Condition codes, numbered as the cond field of B.cond and CSINC.
 */
/*
 */
enum a64_cond {
	A64_CC_EQ = 0, A64_CC_NE = 1, A64_CC_HS = 2, A64_CC_LO = 3,
	A64_CC_MI = 4, A64_CC_PL = 5, A64_CC_VS = 6, A64_CC_VC = 7,
	A64_CC_HI = 8, A64_CC_LS = 9, A64_CC_GE = 10, A64_CC_LT = 11,
	A64_CC_GT = 12, A64_CC_LE = 13, A64_CC_AL = 14
};

/*
 * The MIR opcodes of arm64 (cg_inst.opcode). Their operand forms and def/use
 * are what a64_operand_info reports.
 */
enum a64_op {
	A64_MOV = 1, A64_MOVZ, A64_MOVK, A64_MOVN, A64_ORR_IMM_ZR,
	A64_ADD, A64_SUB, A64_AND, A64_ORR, A64_EOR, A64_MVN, A64_NEG,
	A64_MUL, A64_SDIV, A64_UDIV, A64_LSL, A64_LSR, A64_ASR,
	A64_SXTB, A64_SXTH, A64_SXTW, A64_UXTB, A64_UXTH, A64_UXTW,
	A64_CMP, A64_CSET, A64_REV16, A64_REV,
	A64_ADRP, A64_ADD_LO12, A64_LDR_GOT,
	A64_LDR, A64_STR, A64_LDR_FP, A64_STR_FP, A64_LDP, A64_STP,
	A64_B, A64_BCOND, A64_CBZ, A64_CBNZ, A64_TBZ, A64_TBNZ, A64_BL, A64_RET, A64_JMP_TABLE, A64_JT_TARGET,
	A64_SUB_SP, A64_ALLOCA_ADDR, A64_MOV_FROM_SP, A64_MOV_TO_SP,
	A64_FMOV, A64_FMOV_TO_GPR, A64_FMOV_FROM_GPR, A64_FMOV_ZERO,
	A64_FADD, A64_FSUB, A64_FMUL, A64_FDIV, A64_FNEG, A64_FCMP,
	A64_SCVTF, A64_UCVTF, A64_FCVTZS, A64_FCVTZU, A64_FCVT,
	/* C99/C17 phases: atomics, TLS (ZC_STUB paths until then) */
	A64_LDAR, A64_STLR, A64_ATOMIC_RMW_LOOP, A64_CMPXCHG_LOOP, A64_DMB,
	A64_MRS_TP, A64_TLS_LE, A64_TLS_IE, A64_TLS_GD,
	A64_ASM,		/* an inline assembly statement: the description is cg_inst.inline_asm; no operands */
	A64_TRAP,		/* brk #1: no operands */
	A64_UMULH, A64_SMULH,
	A64_ROR,
	A64_OP_LIMIT
};

/*
 * The kind of one argument or return value under the AAPCS64.
 */
enum a64_arg_kind {
	A64_ARG_NONE,		/* void */
	A64_ARG_GPR,		/* integer, pointer, or composite <= 16 bytes in general registers */
	A64_ARG_FPR,		/* F32, F64, F128 scalar in one V register */
	A64_ARG_HFA,		/* homogeneous floating-point aggregate: 1..4 members of one type in V registers */
	A64_ARG_INDIRECT	/* composite > 16 bytes (not an HFA): passed as a pointer to a caller-made copy */
};

/*
 * The classification of one argument or return value.
 */
struct a64_classification {
	enum a64_arg_kind kind;
	unsigned reg_count;		/* GPR: 1 or 2; FPR: 1; HFA: 1..4; INDIRECT: 1 (the pointer) */
	enum ir_type member_type;	/* FPR and HFA: F32, F64 or F128 */
	unsigned member_size;		/* FPR and HFA: 4, 8 or 16 */
	uint64_t size;			/* the value's size in bytes */
	unsigned align;			/* the value's natural alignment */
};

/*
 * Where one register-sized piece of a value travels.
 */
struct a64_part {
	cg_reg reg;			/* X0..X7, V0..V7, or CG_REG_NONE when on the stack */
	uint64_t value_offset;		/* offset of the piece inside the value */
	unsigned size;			/* bytes of the piece: 1..8 for GPR, 4/8/16 for FPR */
};

/*
 * Where one argument (or the return value) travels.
 */
struct a64_arg_loc {
	struct a64_classification cls;
	unsigned part_count;		/* 0 when wholly on the stack */
	struct a64_part parts[4];
	int on_stack;
	uint64_t stack_offset;		/* from the first stack argument (sp at the call) */
	uint64_t stack_size;		/* bytes reserved, a multiple of 8 */
	int by_reference;		/* INDIRECT: the value travels as a pointer (in parts[0] or on the stack) */
	int indirect_result;		/* return value only: caller passes the result address in x8 */
};

/*
 * The whole layout of one call or of one function's parameters.
 */
struct a64_call_layout {
	unsigned arg_count;
	struct a64_arg_loc *args;	/* arena */
	struct a64_arg_loc ret;
	unsigned gpr_used;		/* NGRN at the end: general registers used by arguments */
	unsigned fpr_used;		/* NSRN at the end */
	uint64_t nsaa;			/* NSAA at the end, not rounded (va_start's __stack offset) */
	uint64_t stack_bytes;		/* NSAA at the end, rounded up to 16 (outgoing area size) */
};

/*
 * Calling convention and frame (a64_abi.c)
 */

/*
 * Classifies a scalar or an aggregate: general registers, one V register,
 * an HFA in V registers, or indirect (a composite over 16 bytes).
 */
void a64_classify(enum ir_type type, const struct ir_agg *agg, struct a64_classification *out);

/*
 * Tells whether an aggregate is a homogeneous floating-point aggregate of 1
 * to 4 members of one type (leaves at one offset and type counted once):
 * 1 with the member type and count, or 0.
 */
int a64_is_hfa(const struct ir_agg *agg, enum ir_type *member_type, unsigned *member_count);

/*
 * Places the arguments and the return value of a call or of a function's
 * parameters by the AAPCS64 stages (NGRN, NSRN, NSAA); an indirect result
 * takes x8.  The argument array is allocated in arena.
 */
void a64_layout_call(unsigned count, const enum ir_type *types, const struct ir_agg *const *aggs, enum ir_type ret_type, const struct ir_agg *ret_agg, struct zc_arena *arena, struct a64_call_layout *layout);

/*
 * Lays out the frame of an allocated function: the frame record at the
 * bottom above the outgoing area, callee-saved saves, slots, prologue and
 * epilogues, and large offsets through x15.
 */
void a64_finish_frame(struct cg_func *func);

/*
 * Appends the load or store of a physical register from or to a spill slot.
 */
void a64_spill_code(struct cg_func *func, struct zc_vec *insts, cg_reg reg, unsigned reg_class, int32_t slot, int is_load);

/*
 * Appends instructions that compute the effective address of memory into reg.
 */
void a64_address_code(struct cg_func *func, struct zc_vec *insts, cg_reg reg, const struct cg_operand *memory);

/*
 * Instruction selection (a64_isel.c)
 */

/*
 * Lowers one IR function into MIR with virtual registers: 0, or -1 after a
 * diagnostic.
 */
int a64_lower_function(struct cg_func *out, const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);

/*
 * Reports the uses, definitions, fixed registers, clobbers and terminator,
 * call and copy flags of one MIR instruction.
 */
void a64_operand_info(const struct cg_inst *inst, struct cg_operand_info *info);

/*
 * Appends the blocks one terminator can reach.
 */
void a64_successors(const struct cg_inst *terminator, struct zc_vec *succs);

/*
 * Immediate encodability and field patching (a64_bits.c), linked into cc,
 * as and ld.
 */
/*
 * Tells whether value is a logical (bitmask) immediate of width bits: 1
 * with its N, immr and imms fields, or 0.
 */
int a64_logical_immediate(uint64_t value, unsigned width, unsigned *n, unsigned *immr, unsigned *imms);

/*
 * Tells whether value is an add/sub immediate: 1 when it is 0..4095 or a
 * multiple of 4096 up to 0xfff000, with its imm12 and shift flag; 0 otherwise.
 */
int a64_add_immediate(uint64_t value, unsigned *imm12, unsigned *shift12);

/*
 * Writes a resolved value into the field of word that reloc_type names: 0,
 * or -1 with message set when the value does not fit or is misaligned.
 */
int a64_patch_field(uint32_t reloc_type, uint32_t *word, int64_t value, const char **message);

/*
 * Assembly text (a64_emit.c)
 */

/*
 * Writes one function's body as arm64 assembly: block labels, instructions,
 * far branches and jump tables.
 */
void a64_emit_body(const struct cg_func *func, const struct ir_module *module, struct zc_buf *out);

/*
 * Returns the name of a register accessed with size bytes.
 */
const char *a64_register_name(cg_reg reg, unsigned size);

/* The tables the target layer registers (a64_isel.c defines the first, a64_enc.c the second, a64_reloc.c the third). */
extern const struct cg_target_ops a64_cg_target_ops;
extern const struct as_target_ops a64_as_target_ops;
extern const struct lk_target_ops a64_lk_target_ops;

/* a64_enc.c: the instruction encoder, callable without an assembler (tests). */

/*
 * What one parsed assembly operand is.
 */
enum a64_operand_kind {
	A64_OPD_REG,		/* reg, size: 4 (w/s), 8 (x/d), 16 (q), 1 (b, FP only), 2 (h, FP only) */
	A64_OPD_IMM,		/* '#' expr, with an optional modifier (:lo12: ...) */
	A64_OPD_MEM,		/* [base], [base, #imm], [base, #imm]!, [base], #imm, [base], xm, [base, xm{, lsl|sxtx #s}], [base, wm, uxtw|sxtw {#s}] */
	A64_OPD_TARGET,		/* branch or call target expression; or the symbol of adrp/adr */
	A64_OPD_SHIFT,		/* "lsl #n" / "lsr #n" / "asr #n" / "ror #n" after a register (shifted-register forms) */
	A64_OPD_EXTEND,		/* "uxtw {#n}", "sxtx {#n}" and the other extensions after the index of an extended register */
	A64_OPD_COND,		/* a condition name (cset, b.cond is parsed from the mnemonic) */
	A64_OPD_SYSREG,		/* tpidr_el0, cntvct_el0, s3_3_c14_c0_2, ... */
	A64_OPD_BARRIER,	/* ish, ishld, sy, ... */
	A64_OPD_SYSOP,		/* civac, cvau, ivau, ... (the operation of dc and ic) */
	A64_OPD_PSTATE,		/* daifset, daifclr: a field of the processor state that only msr #imm writes */
	A64_OPD_LITERAL,	/* '=' expr: the value ldr loads from a literal pool, or moves when it fits one movz */
	A64_OPD_FIMM,		/* '#' floating-point constant: expr.value holds its binary64 bits */
	A64_OPD_VECTOR,		/* a vector register with its arrangement: v0.16b and the others */
	A64_OPD_LANE,		/* one lane of a vector register: v0.s[1] */
	A64_OPD_LIST,		/* a list of 1 to 4 vector registers: { v0.4s, v1.4s } or { v0.4s-v3.4s } */
	A64_OPD_MSL,		/* "msl #n" after the immediate of movi and mvni */
	A64_OPD_LIST_LANE	/* one lane of each register of a list: { v0.s, v1.s }[1] */
};

#define A64_MEM_OFFSET		0U	/* [base{, #imm}] */
#define A64_MEM_PRE_INDEX	1U	/* [base, #imm]! */
#define A64_MEM_POST_INDEX	2U	/* [base], #imm */
#define A64_MEM_REGISTER	3U	/* [base, xm{, lsl|sxtx #s}] or [base, wm, uxtw|sxtw {#s}] */
#define A64_MEM_POST_REGISTER	4U	/* [base], xm: the loads and stores of structures */

/*
 * One parsed assembly operand.
 */
struct a64_asm_operand {
	enum a64_operand_kind kind;
	cg_reg reg;			/* REG; or MEM base (X0..X30 or A64_SP) */
	unsigned size;			/* REG: 4, 8, 16 (or 1, 2 for b/h FP names) */
	int is_fp;			/* REG: a V register named b/h/s/d/q */
	unsigned mem_mode;		/* MEM: A64_MEM_* */
	cg_reg index;			/* MEM register offset, or the register of a post-index */
	unsigned extend;		/* MEM register offset: 0 for lsl or none, or the option 2 uxtw, 6 sxtw, 7 sxtx */
	unsigned shift_type;		/* SHIFT: 0 lsl, 1 lsr, 2 asr, 3 ror; MEM register offset: 0 */
	unsigned shift_amount;		/* SHIFT, MSL, EXTEND or MEM register offset */
	unsigned value;			/* EXTEND: the option (0 uxtb .. 7 sxtx); MEM register offset: 1 when an amount is written; COND: enum a64_cond; SYSREG: encoded op0:op1:CRn:CRm:op2; BARRIER: CRm option; SYSOP: encoded op1:CRn:CRm:op2; VECTOR: the number of the arrangement, 0 8B, 1 16B, 2 4H, 3 8H, 4 2S, 5 4S, 6 1D, 7 2D; LANE: the base-2 logarithm of the element in bytes; LIST: the number of the arrangement; LIST_LANE: as LANE */
	unsigned pstate;		/* PSTATE, or a SYSREG that msr #imm also writes: the encoded op1:CRn:op2 plus 1; 0 otherwise */
	struct as_expr expr;		/* IMM value, MEM displacement, TARGET, LITERAL value */
	int prefixed;			/* IMM: the number is written with 0x, 0b or a leading zero, which fmov does not take */
	int offset_written;		/* MEM: an offset is written inside the brackets, which the loads and stores of structures do not take */
	unsigned lane;			/* LANE and LIST_LANE: the index */
	unsigned count;			/* LIST and LIST_LANE: the number of registers, the first of which is reg */
};

/*
 * What stands at one operand of an instruction, for the words that are read
 * by their place.
 */
enum a64_operand_place_bits {
	A64_PLACE_LITERAL = 1,		/* the literal a load reads, where an upper case word is a symbol */
	A64_PLACE_CONDITION = 2,	/* a condition */
	A64_PLACE_BARRIER = 4,		/* a barrier option */
	A64_PLACE_NUMBER = 8,		/* a number alone, as of svc, where no shift or extension is read */
	A64_PLACE_MOVE_WIDE = 16,	/* the number of movz, movk and movn, where no register is read */
	A64_PLACE_EXTEND = 32		/* an extension operand such as uxtb */
};

/*
 * One parsed instruction, operands in written order (destination first).
 */
struct a64_asm_inst {
	const char *mnemonic;		/* exactly as written, e.g. "ldr", "b.ne", "mov" */
	unsigned operand_count;
	struct a64_asm_operand op[5];
};

/*
 * One field the encoder could not finish.
 */
struct a64_enc_fixup {
	uint32_t reloc_type;		/* R_AARCH64_* to emit when it stays unresolved */
	struct as_expr expr;		/* the operand's expression as written */
	int pc_relative;
	unsigned flags;			/* AS_FIXUP_* */
};

/*
 * One encoded instruction word and its fixup.
 */
struct a64_encoded {
	uint32_t word;			/* the instruction, with the fixup's field zero */
	unsigned fixup_count;		/* 0 or 1 */
	struct a64_enc_fixup fixup;
};


/*
 * Encodes one parsed instruction: 0 with the word and its fixup, or -1 with
 * message set when no form takes the operands.
 */
int a64_encode(const struct a64_asm_inst *inst, struct a64_encoded *out, const char **message);

/*
 * Tells whether a floating-point constant, or an integer constant, is one of
 * the immediates of FMOV: 1 with its 8 bits, or 0.
 */
int a64_float_immediate(const struct a64_asm_operand *operand, unsigned *imm8);

/*
 * Parses one operand (register, #immediate with modifier, memory, target,
 * shift, condition, barrier): 0, or -1 after a diagnostic.  A system register
 * is read by the caller, in its place in mrs and msr.  place is a set of
 * A64_PLACE_* bits that says what stands at the operand.
 */
int a64_parse_operand(struct as_ctx *ctx, struct as_lexer *lex, struct a64_asm_operand *operand, unsigned place);

/*
 * Tells whether an amount, a '#' or a digit, follows a shift name or msl.
 */
int a64_amount_follows(const struct as_lexer *lex, const struct as_token *token);

/*
 * Returns the hardware number of a register; the stack pointer and the zero
 * register are both 31.
 */
unsigned a64_hw_number(cg_reg reg);

/*
 * Tells whether an expression is a number, with no symbol in it.
 */
int a64_is_constant(const struct as_expr *expr);

/*
 * Parses the amount after a shift name, an optional '#' and a constant from 0
 * to 63: 0, or -1 after a diagnostic.
 */
int a64_parse_shift_amount(struct as_ctx *ctx, struct as_lexer *lex, unsigned *amount);

/* a64_vec.c: the vector instructions. */

/*
 * Encodes a vector instruction: 0 with its word, 1 when no vector
 * instruction has this mnemonic, or -1 with message set when none of its
 * forms takes the operands.
 */
int a64_vec_encode(const struct a64_asm_inst *inst, uint32_t *word, const char **message);

/*
 * Parses a vector operand: 1 when it read one, 0 when the text is not one
 * (and nothing is consumed), or -1 after a diagnostic.
 */
int a64_vec_parse_operand(struct as_ctx *ctx, struct as_lexer *lex, struct a64_asm_operand *operand);

/*
 * Linker relocations (a64_reloc.c)
 */

/*
 * Records the GOT, PLT, TLS and dynamic needs of one relocation: 0, or -1
 * after a diagnostic.
 */
int a64_lk_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);

/*
 * Computes and writes one relocated field, or emits a dynamic relocation: 0,
 * or -1 after a diagnostic.
 */
int a64_lk_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);

/*
 * Writes one PLT entry: adrp x16, ldr x17 from the GOT slot, br x17, nop.
 */
void a64_lk_write_plt_entry(unsigned char *entry, uint64_t entry_address, uint64_t got_slot_address);

/*
 * The state of lowering one IR function into MIR, shared by the integer and
 * floating parts of instruction selection.
 */
struct a64_isel {
	struct cg_func *out;
	const struct ir_module *module;
	const struct ir_func *func;
	struct zc_diag *diag;
	struct zc_arena *arena;
	cg_reg *vreg_map;		/* IR vreg -> cg virtual register (GPR or FPR), or CG_REG_NONE for F128 */
	int32_t *f128_slot;		/* IR vreg -> cg slot of a long double value, or -1 */
	unsigned *use_count;		/* IR vreg -> number of uses in the function */
	unsigned *def_count;		/* IR vreg -> number of definitions in the function */
	unsigned char *vreg_widths;	/* IR vreg -> upper bound on nonzero low bits (1..64), or NULL */
	uint32_t block_base;		/* MIR block of IR block 0 (1: block 0 is the entry block) */
	uint32_t current;		/* MIR block being appended to */
	uint32_t *block_inst_base;	/* IR block index -> starting flat instruction index */
	uint32_t current_inst_id;	/* flat index of the IR instruction currently being lowered */
	struct a64_call_layout params;	/* layout of the function's own parameters */
	cg_reg indirect_result;		/* vreg holding x8 (the caller's result address), or CG_REG_NONE */
	int32_t gr_save_slot;		/* variadic GR save area, or -1 */
	int32_t vr_save_slot;		/* variadic VR save area, or -1 */
	uint64_t max_call_stack;	/* largest outgoing argument area */
	unsigned jump_table_count;
	int32_t entry_args_slot;	/* zero-size slot standing for the first stack argument of this function (finish_frame places it), or -1 when none was needed */
	const struct ir_inst **folded_address;	/* IR vreg -> the slotaddr that defines it when its one use is the address of a load or store in the same block and is folded into it, else NULL */
	struct cg_mem_form *mem_form;	/* flat IR instruction index -> folded base + index * scale + extend */
	unsigned char *folded_inst;	/* flat IR instruction index -> 1 when folded and not emitted */
	unsigned char *alu_mod_kind;	/* flat IR instruction index -> 0 none, 1 lsl, 2 sxtw, 3 uxtw */
	unsigned char *alu_mod_shift;	/* flat IR instruction index -> shift amount for lsl */
	ir_vreg *alu_mod_rhs;		/* flat IR instruction index -> folded second-operand source vreg */
	unsigned char *alu_swap;	/* flat IR instruction index -> 1 when commutative operands swap */
};

/*
 * Returns the MIR memory operand for a LOAD or STORE at inst_id, using its
 * folded base + index * scale + extend form when present.
 */
struct cg_operand a64_load_store_address(struct a64_isel *isel, const struct ir_inst *inst, uint32_t inst_id, unsigned size);

/*
 * Floating point (a64_fp.c)
 */

/*
 * Lowers one floating-point instruction: FP instructions for F32 and F64,
 * binary128 helper calls through slots for F128.  next is the following
 * instruction, for a comparison fused with its branch.
 */
void a64_fp_lower(struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);

/*
 * Helpers of instruction selection that the floating-point part also uses (a64_isel.c): a new
 * virtual register, instruction appenders, constant and operand makers, memory operands and
 * copies, the call instruction, register widths, and the test for a comparison fused with its
 * branch.
 */

/* Makes a new virtual register of a class. */
cg_reg a64_new_register(struct a64_isel *isel, unsigned reg_class);

/* Appends an instruction of one, two or three operands to the block being lowered. */
void a64_emit1(struct a64_isel *isel, uint32_t opcode, struct cg_operand first);
void a64_emit2(struct a64_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
void a64_emit3(struct a64_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third);

/* Moves a constant into a register by the shortest of the move, bitmask and move-keep forms. */
void a64_move_constant(struct a64_isel *isel, cg_reg dst, uint64_t value, unsigned size);

/* Returns the register of an IR value: a register as it is, a constant or a symbol address made in a new register. */
cg_reg a64_value(struct a64_isel *isel, const struct ir_operand *operand, enum ir_type type);

/* Returns the memory operand of base plus offset for an access of access_size bytes. */
struct cg_operand a64_address(struct a64_isel *isel, const struct ir_operand *base, int64_t offset, unsigned access_size);

/* Returns a memory operand moved by extra bytes and accessing size bytes. */
struct cg_operand a64_memory_at(struct a64_isel *isel, const struct cg_operand *memory, int64_t extra, unsigned size);

/* Copies size bytes between two memory operands. */
void a64_copy_memory(struct a64_isel *isel, const struct cg_operand *dst, const struct cg_operand *src, uint64_t size);

/* Appends a call and notes that the function calls; the masks name the registers the call reads. */
void a64_emit_call(struct a64_isel *isel, struct cg_operand callee, unsigned gpr_mask, unsigned fpr_mask, unsigned uses_x8, uint64_t stack_bytes);

/* Returns the register operand size of an integer type (8 for 64 bits, else 4) and the mask of its bits. */
unsigned a64_reg_size(enum ir_type type);
uint64_t a64_type_mask(enum ir_type type);

/* Extends the low byte or halfword of a register into dst as a 32-bit value. */
void a64_extend_register(struct a64_isel *isel, cg_reg dst, cg_reg src, enum ir_type type, int is_signed);

/* Puts an integer operand into a register that is already chosen. */
void a64_load_scalar_into(struct a64_isel *isel, cg_reg dst, const struct ir_operand *operand, enum ir_type type);

/* Tells whether a comparison and the conditional branch after it are lowered together. */
int a64_branch_fused(const struct a64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);

/* Returns the machine block of an IR block. */
uint32_t a64_ir_block(const struct a64_isel *isel, uint32_t block);

#endif
