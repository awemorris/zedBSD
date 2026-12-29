/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The riscv64 target: the lp64d calling convention, instruction selection
 * into MIR, F and D instructions for float and double and binary128 helper
 * calls for long double, the assembly text with lengthened branches, the
 * instruction encoder of the assembler with its pseudo-instructions, and
 * the linker relocations.  No compressed instruction is generated.
 */

#ifndef ZCC_RISCV64_RV_H
#define ZCC_RISCV64_RV_H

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
 * The integer registers are numbered so that the hardware register number
 * (the rd/rs1/rs2 field) is the id less RV_X0; the floating-point registers
 * so that it is the id less RV_F0.
 */
enum rv_reg {
	RV_X0 = 1, RV_X1, RV_X2, RV_X3, RV_X4, RV_X5, RV_X6, RV_X7,
	RV_X8, RV_X9, RV_X10, RV_X11, RV_X12, RV_X13, RV_X14, RV_X15,
	RV_X16, RV_X17, RV_X18, RV_X19, RV_X20, RV_X21, RV_X22, RV_X23,
	RV_X24, RV_X25, RV_X26, RV_X27, RV_X28, RV_X29, RV_X30, RV_X31,
	RV_F0, RV_F1, RV_F2, RV_F3, RV_F4, RV_F5, RV_F6, RV_F7,
	RV_F8, RV_F9, RV_F10, RV_F11, RV_F12, RV_F13, RV_F14, RV_F15,
	RV_F16, RV_F17, RV_F18, RV_F19, RV_F20, RV_F21, RV_F22, RV_F23,
	RV_F24, RV_F25, RV_F26, RV_F27, RV_F28, RV_F29, RV_F30, RV_F31,
	RV_REG_LIMIT
};

/* ABI names used by the backend (the psABI register convention). */
#define RV_ZERO	RV_X0
#define RV_RA	RV_X1
#define RV_SP	RV_X2
#define RV_GP	RV_X3
#define RV_TP	RV_X4
#define RV_T0	RV_X5
#define RV_S0	RV_X8	/* frame pointer */
#define RV_A0	RV_X10
#define RV_T4	RV_X29	/* reserved: large-offset address temporary, never allocated */
#define RV_T5	RV_X30	/* spill scratch */
#define RV_T6	RV_X31	/* spill scratch */
#define RV_FA0	RV_F10
#define RV_FT10	RV_F30	/* spill scratch */
#define RV_FT11	RV_F31	/* spill scratch */

/* The size of the variadic register save area: a0 to a7. */
#define RV_SAVE_AREA_BYTES	64U

/*
 * The bit of cg_func.target_flags that says a function keeps the variadic
 * register save area just below s0.  The lowering of a variadic function sets
 * it; the frame layout and the load of the return address both read it, so
 * they agree on where ra is saved.
 */
#define RV_FUNC_SAVE_AREA	1U

/* Register classes (index into the cg_reg_class table). */
#define RV_CLASS_GPR	0U
#define RV_CLASS_FPR	1U

/*
 * Branch conditions of RV_BCC (operand 0), the B-type funct3 values.
 */
enum rv_cond {
	RV_CC_EQ = 0, RV_CC_NE = 1, RV_CC_LT = 4, RV_CC_GE = 5, RV_CC_LTU = 6, RV_CC_GEU = 7
};

/*
 * The rounding mode field of floating instructions.
 */
enum rv_round {
	RV_RM_RNE = 0, RV_RM_RTZ = 1, RV_RM_RDN = 2, RV_RM_RUP = 3, RV_RM_RMM = 4, RV_RM_DYN = 7
};

/*
 * The MIR opcodes of riscv64 (cg_inst.opcode). Their operand forms and def/use
 * are what rv_operand_info reports.
 */
enum rv_op {
	RV_MV = 1, RV_LI, RV_LUI, RV_LA,
	RV_ADD, RV_ADDW, RV_SUB, RV_SUBW, RV_AND, RV_OR, RV_XOR,
	RV_SLL, RV_SLLW, RV_SRL, RV_SRLW, RV_SRA, RV_SRAW, RV_SLT, RV_SLTU,
	RV_ADDI, RV_ADDIW, RV_ANDI, RV_ORI, RV_XORI, RV_SLTI, RV_SLTIU,
	RV_SLLI, RV_SLLIW, RV_SRLI, RV_SRLIW, RV_SRAI, RV_SRAIW,
	RV_MUL, RV_MULW, RV_DIV, RV_DIVU, RV_DIVW, RV_DIVUW, RV_REM, RV_REMU, RV_REMW, RV_REMUW,
	RV_LB, RV_LH, RV_LW, RV_LD, RV_LBU, RV_LHU, RV_LWU,
	RV_SB, RV_SH, RV_SW, RV_SD,
	RV_SLOTADDR,
	RV_BCC, RV_J, RV_JMP_TABLE, RV_JT_TARGET, RV_CALL, RV_CALLR, RV_RET,
	RV_SUB_SP, RV_ALLOCA_ADDR,
	RV_FLW, RV_FLD, RV_FSW, RV_FSD,
	RV_FMV_S, RV_FMV_D, RV_FNEG_S, RV_FNEG_D,
	RV_FADD_S, RV_FADD_D, RV_FSUB_S, RV_FSUB_D, RV_FMUL_S, RV_FMUL_D, RV_FDIV_S, RV_FDIV_D,
	RV_FEQ_S, RV_FEQ_D, RV_FLT_S, RV_FLT_D, RV_FLE_S, RV_FLE_D,
	RV_FCVT_S_D, RV_FCVT_D_S,
	RV_FCVT_W_S, RV_FCVT_WU_S, RV_FCVT_L_S, RV_FCVT_LU_S,
	RV_FCVT_W_D, RV_FCVT_WU_D, RV_FCVT_L_D, RV_FCVT_LU_D,
	RV_FCVT_S_W, RV_FCVT_S_WU, RV_FCVT_S_L, RV_FCVT_S_LU,
	RV_FCVT_D_W, RV_FCVT_D_WU, RV_FCVT_D_L, RV_FCVT_D_LU,
	RV_FMV_X_W, RV_FMV_X_D, RV_FMV_W_X, RV_FMV_D_X,
	/* C99/C17 phases: stack save, atomics, TLS (ZC_STUB paths until then) */
	RV_SP_SAVE, RV_SP_RESTORE,
	RV_LR, RV_SC, RV_AMO, RV_FENCE, RV_CAS, RV_ATOMIC_SUBWORD,
	RV_TLS_LE, RV_TLS_IE, RV_TLS_GD,
	RV_ASM,		/* an inline assembly statement: the description is cg_inst.inline_asm; no operands */
	RV_TRAP,	/* ebreak: no operands */
	RV_MULHU, RV_MULH,
	RV_OP_LIMIT
};

/*
 * Where one part of an argument (or of the return value) travels.
 */
struct rv_part {
	cg_reg reg;			/* a0..a7, fa0..fa7, or CG_REG_NONE when this part is on the stack */
	uint64_t value_offset;		/* offset of the part inside the value */
	unsigned size;			/* bytes of the value in this part: 1..8 */
	int is_float;			/* travels in a floating register (F32 or F64 leaf) */
	enum ir_type type;		/* the scalar type of the part (I8..I64, F32, F64) */
	uint64_t stack_offset;		/* when reg is CG_REG_NONE: from the first stack argument */
};

/*
 * Where one argument (or the return value) travels.
 */
struct rv_arg_loc {
	unsigned part_count;		/* 1 or 2 (0 for void) */
	struct rv_part parts[2];
	int by_reference;		/* aggregate larger than 2*XLEN: a pointer travels instead (part 0) */
	int hidden_result;		/* return value only: the caller passes the result address in a0 */
	uint64_t stack_size;		/* stack bytes this argument uses, a multiple of 8 */
};

/*
 * The whole layout of one call or of one function's parameters.
 */
struct rv_call_layout {
	unsigned arg_count;
	struct rv_arg_loc *args;	/* arena */
	struct rv_arg_loc ret;
	unsigned gp_used;		/* a-registers used by arguments (hidden result included) */
	unsigned fp_used;		/* fa-registers used */
	uint64_t stack_bytes;		/* argument area size, a multiple of 16 */
};

/*
 * The state of lowering one IR function, shared by rv_isel.c and rv_fp.c.
 */
struct rv_isel {
	struct cg_func *out;
	const struct ir_module *module;
	const struct ir_func *func;
	struct zc_diag *diag;
	struct zc_arena *arena;
	cg_reg *vreg_map;		/* IR vreg -> cg virtual register (GPR or FPR), CG_REG_NONE for F128 */
	int32_t *f128_slot;		/* IR vreg -> 16-byte slot of a long double value, or -1 */
	unsigned *use_count;
	unsigned *def_count;
	uint32_t block_base;		/* MIR block of IR block 0 (1) */
	uint32_t current;		/* MIR block being appended to */
	struct rv_call_layout params;
	cg_reg hidden_result;		/* vreg holding the caller's result address, or CG_REG_NONE */
	uint64_t max_call_stack;
	unsigned jump_table_count;
	unsigned label_count;		/* .L labels for %pcrel_lo, numbered per function */
	const struct ir_inst **folded_address;	/* IR vreg -> the SLOTADDR that folds into its one load or store, or NULL */
	int32_t save_mark_slot;		/* the slot that marks the variadic register save area, or -1 */
};

/*
 * Calling convention and frame (rv_abi.c)
 */

/*
 * Places the arguments and the return value of a call or of a function's
 * parameters by the lp64d convention: integer and floating registers,
 * flattened small structs, arguments larger than 2*XLEN by reference.
 * fixed_count, when not NULL, is the count of named arguments (variadic
 * ones never use floating registers).  The argument array is allocated in
 * arena.
 */
void rv_layout_call(unsigned count, const enum ir_type *types, const struct ir_agg *const *aggs, const unsigned *fixed_count, enum ir_type ret_type, const struct ir_agg *ret_agg, struct zc_arena *arena, struct rv_call_layout *layout);

/*
 * Tells whether an aggregate flattens into at most two parts that may travel
 * in floating registers (the psABI hardware floating-point rules): 1 with
 * the parts, or 0.
 */
int rv_flatten_agg(const struct ir_agg *agg, struct rv_part parts[2], unsigned *count);

/*
 * Lays out the frame of an allocated function: ra and s0, callee-saved
 * saves, the variadic save area, slots, prologue and epilogues, and large
 * offsets through t4.
 */
void rv_finish_frame(struct cg_func *func);

/*
 * Returns the offset from s0 of the slot where the prologue saves ra: just
 * below the variadic register save area when the function keeps one.
 */
int64_t rv_saved_ra_offset(const struct cg_func *func);

/*
 * Appends the load or store of a physical register from or to a spill slot.
 */
void rv_spill_code(struct cg_func *func, struct zc_vec *insts, cg_reg reg, unsigned reg_class, int32_t slot, int is_load);

/*
 * Instruction selection (rv_isel.c)
 */

/*
 * Lowers one IR function into MIR with virtual registers: 0, or -1 after a
 * diagnostic.
 */
int rv_lower_function(struct cg_func *out, const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);

/*
 * Reports the uses, definitions, fixed registers, clobbers and terminator,
 * call and copy flags of one MIR instruction.
 */
void rv_operand_info(const struct cg_inst *inst, struct cg_operand_info *info);

/*
 * Appends the blocks one terminator can reach.
 */
void rv_successors(const struct cg_inst *terminator, struct zc_vec *succs);

/*
 * Floating point (rv_fp.c)
 */

/*
 * Lowers one floating-point instruction: F and D instructions for F32 and
 * F64, binary128 helper calls for F128.  next is the following instruction,
 * for a comparison fused with its branch.
 */
void rv_fp_lower(struct rv_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);

/*
 * Instruction order (rv_tune.c, rv_sched.c)
 */

/* The kinds of instruction the issue model tells apart. */
enum rv_sched_class {
	RV_SC_INT,	/* an addition, a logical operation, a comparison or an upper immediate */
	RV_SC_SHIFT,
	RV_SC_MUL,
	RV_SC_DIV,
	RV_SC_LOAD,	/* integer registers */
	RV_SC_STORE,
	RV_SC_FLOAD,
	RV_SC_FSTORE,
	RV_SC_FARITH,	/* fadd, fsub, fmul */
	RV_SC_FDIV_S,
	RV_SC_FDIV_D,
	RV_SC_FMOVE,	/* fsgnj family, fmv between the register files */
	RV_SC_FCMP,
	RV_SC_ITOF,
	RV_SC_FTOI,
	RV_SC_FWIDEN,	/* fcvt.d.s */
	RV_SC_FNARROW,	/* fcvt.s.d */
	RV_SC_BRANCH,
	RV_SC_LIMIT
};

/* The timing of one class, in cycles. */
struct rv_class_timing {
	unsigned char busy;		/* until the next instruction may issue */
	unsigned char latency;		/* until an instruction that reads the result may issue; 0 when there is no result */
	unsigned char repeat;		/* until the next instruction of the same class may issue; 0 when busy says it */
	unsigned char waits_memory;	/* 1 when it does not issue within memory_wait of the last memory instruction */
};

/* The issue rules of one CPU. */
struct rv_tune {
	struct rv_class_timing timing[RV_SC_LIMIT];
	unsigned char memory_wait;
	unsigned char memory_hold;	/* a simple integer instruction or a branch issued sooner than this after a memory instruction lets nothing pass before it; 0 when the CPU has no such rule */
	unsigned char pair[RV_SC_LIMIT][RV_SC_LIMIT];	/* 1 when the older and the younger class may issue together */
};

/* The most instructions one region that is reordered holds; a longer run is cut. */
#define RV_SCHED_REGION_LIMIT	64U

/*
 * Returns the issue rules of the CPU tune names, or NULL when the CPU has no
 * table.
 */
const struct rv_tune *rv_tune_for(enum zc_tune tune);

/*
 * Orders the instructions inside the blocks of an allocated function for the
 * CPU tune names; nothing changes for a CPU without issue rules.
 */
void rv_schedule(struct cg_func *func, enum zc_tune tune);

/*
 * Tells whether an instruction stays where it is, with nothing moved across
 * it: 1 or 0.
 */
int rv_sched_is_barrier(const struct cg_inst *inst);

/*
 * Returns the class of an instruction (enum rv_sched_class), or RV_SC_LIMIT
 * for an instruction the issue model has no class for.
 */
unsigned rv_sched_class(const struct cg_inst *inst);

/*
 * Returns the registers an instruction of an allocated function reads and
 * writes, named or not, as one bit per physical register (bit 0 is x0, whose
 * bit is never set).
 */
void rv_sched_regs(const struct cg_inst *inst, uint64_t *uses, uint64_t *defs);

/*
 * Tells whether order is a valid order of the count instructions of one
 * region: each of 0 to count - 1 once, with every pair that depends on one
 * another left as it was, and no barrier among them: 1 or 0.
 */
int rv_sched_order_is_valid(const struct cg_inst *insts, uint32_t count, const uint32_t *order);

/*
 * Stops the compiler with an internal error when order is not a valid order
 * of the region.
 */
void rv_sched_check(const struct cg_inst *insts, uint32_t count, const uint32_t *order);

/*
 * Returns the cycles the issue model of table takes for one region issued in
 * order, followed by the conditional branch branch (NULL when none follows).
 */
int rv_sched_cost(const struct rv_tune *table, const struct cg_inst *insts, uint32_t count, const uint32_t *order, const struct cg_inst *branch);

/*
 * Chooses the order of one region, followed by the conditional branch branch
 * (NULL when none follows), and writes it to order: order[i] is the
 * instruction that comes i-th.  The original order is kept unless another is
 * strictly cheaper.
 */
void rv_sched_choose(const struct rv_tune *table, const struct cg_inst *insts, uint32_t count, const struct cg_inst *branch, uint32_t *order);

/*
 * Assembly text (rv_emit.c)
 */

/*
 * Writes one function's body as riscv64 assembly: block labels,
 * instructions, lengthened branches and jump tables.
 */
void rv_emit_body(const struct cg_func *func, const struct ir_module *module, struct zc_buf *out);

/*
 * Returns the ABI name of a register.
 */
const char *rv_register_name(cg_reg reg, unsigned size);

/*
 * Returns the branch condition that holds exactly when cond does not.
 * cond is one of the six of enum rv_cond.
 */
unsigned rv_inverse_condition(unsigned cond);

/*
 * Returns the bytes the instruction expands to (4 for each machine instruction).
 */
unsigned rv_inst_length(const struct cg_inst *inst);

/*
 * One step of building a constant in a register (lui, addiw, addi, slli).
 */
struct rv_const_step {
	unsigned char op;		/* RV_LUI, RV_ADDIW, RV_ADDI, RV_SLLI */
	int64_t imm;			/* LUI: the 20-bit field value; others: the immediate */
};

/*
 * Splits value into the steps that build it in a register: returns 1..8.
 */
unsigned rv_constant_steps(int64_t value, struct rv_const_step steps[8]);

/*
 * What one parsed assembly operand is.
 */
enum rv_operand_kind {
	RV_OPD_XREG,		/* integer register */
	RV_OPD_FREG,		/* floating register */
	RV_OPD_IMM,		/* expression (constant or symbol with a %modifier) */
	RV_OPD_MEM,		/* expr(base): the offset expression and an integer base register */
	RV_OPD_TARGET,		/* branch, jump or call target expression */
	RV_OPD_ROUND,		/* rounding mode name: rne rtz rdn rup rmm dyn */
	RV_OPD_FENCE_SET	/* fence predecessor or successor set: letters of "iorw" */
};

/*
 * One parsed assembly operand.
 */
struct rv_asm_operand {
	enum rv_operand_kind kind;
	cg_reg reg;			/* XREG, FREG, MEM base */
	struct as_expr expr;		/* IMM, MEM offset, TARGET */
	unsigned value;			/* ROUND: enum rv_round; FENCE_SET: the 4-bit set */
};

/*
 * One parsed instruction (operands in written order).
 */
struct rv_asm_inst {
	const char *mnemonic;		/* as written, including ".aq" ".rl" ".aqrl" suffixes */
	unsigned operand_count;
	struct rv_asm_operand op[4];
	struct zc_loc loc;
};

/*
 * One field the encoder could not finish.
 */
struct rv_enc_fixup {
	unsigned offset;		/* from the first byte of the encoded sequence */
	unsigned size;			/* bytes the relocation covers: 4, or 8 for the auipc+jalr pair */
	uint32_t reloc_type;		/* R_RISCV_* */
	int pc_relative;		/* 1 only for BRANCH, JAL, CALL_PLT (resolvable inside the object) */
	int keep_symbol;		/* AS_FIXUP_KEEP_SYMBOL: %pcrel_lo label, GOT and TLS references */
	struct as_expr expr;
};

/*
 * The words and fixups of one encoded instruction or pseudo-instruction.
 */
struct rv_encoded {
	uint32_t words[8];		/* little-endian instruction words, in order */
	unsigned word_count;		/* 1 for a real instruction; more for li, la, call, tail */
	unsigned fixup_count;
	struct rv_enc_fixup fixups[3];
};


/*
 * Encodes one real instruction or pseudo-instruction: 0 with the words and
 * fixups, or -1 with message set.
 */
int rv_encode(const struct rv_asm_inst *inst, struct rv_encoded *out, const char **message);

/*
 * Parses one operand (register, immediate with %modifier, offset(base),
 * target, rounding mode, fence set): 0, or -1 after a diagnostic.
 */
int rv_parse_operand(struct as_ctx *ctx, struct as_lexer *lex, struct rv_asm_operand *operand);

/*
 * Compresses one 32-bit riscv64 instruction word into its 16-bit RV64C form:
 * 1 with *half set when eligible, 0 otherwise.
 */
unsigned rv_compress(uint32_t word, uint16_t *half);

/* The tables the target layer registers. */
extern const struct cg_target_ops rv_cg_target_ops;	/* rv_isel.c */
extern const struct as_target_ops rv_as_target_ops;	/* rv_enc.c */
extern const struct lk_target_ops rv_lk_target_ops;	/* rv_reloc.c */

/*
 * What the common call lowering needs of one call site, whether it came from
 * an IR call or from a helper call of the backend: the callee, the evaluated
 * arguments, and where the result goes.
 */
struct rv_call_request {
	struct cg_operand callee;		/* a symbol or a register operand */
	const unsigned *fixed_count;		/* the count of named arguments of a variadic call, or NULL */
	unsigned arg_count;
	const enum ir_type *types;
	const struct ir_agg *const *aggs;
	const struct cg_operand *values;	/* scalars: a register; long double and aggregates: the memory they are in */
	enum ir_type ret_type;
	const struct ir_agg *ret_agg;
	cg_reg result;				/* scalar result register, or CG_REG_NONE */
	int32_t result_slot;			/* long double result slot, or -1 when the value is dropped */
	struct cg_operand result_memory;	/* aggregate result: the memory the result is stored in, or CG_OPD_NONE */
};

/* rv_isel.c: the selection helpers that rv_fp.c shares. */
cg_reg rv_value(struct rv_isel *isel, const struct ir_operand *operand, enum ir_type type);
void rv_address(struct rv_isel *isel, const struct ir_operand *base, int64_t offset, cg_reg *base_reg, int64_t *disp, int32_t *slot);
struct cg_operand rv_memory(cg_reg base, int64_t disp, int32_t slot, unsigned size);
cg_reg rv_new_register(struct rv_isel *isel, unsigned reg_class);
struct cg_inst *rv_append(struct rv_isel *isel, uint32_t opcode, unsigned operand_count);
struct cg_operand rv_reg_operand(cg_reg reg);
struct cg_operand rv_imm_operand(int64_t value);
void rv_emit1(struct rv_isel *isel, uint32_t opcode, struct cg_operand first);
void rv_emit2(struct rv_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second);
void rv_emit3(struct rv_isel *isel, uint32_t opcode, struct cg_operand first, struct cg_operand second, struct cg_operand third);
void rv_emit_rr(struct rv_isel *isel, uint32_t opcode, cg_reg dest, cg_reg source);
void rv_emit_rrr(struct rv_isel *isel, uint32_t opcode, cg_reg dest, cg_reg left, cg_reg right);
void rv_emit_rri(struct rv_isel *isel, uint32_t opcode, cg_reg dest, cg_reg source, int64_t immediate);
void rv_move_constant(struct rv_isel *isel, cg_reg dst, int64_t value);
uint32_t rv_ir_block(const struct rv_isel *isel, uint32_t block);
int rv_branch_fused(const struct rv_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);
void rv_canonicalize(struct rv_isel *isel, cg_reg reg, enum ir_type type);
cg_reg rv_zero_extended(struct rv_isel *isel, const struct ir_operand *operand, enum ir_type type);
void rv_copy_memory(struct rv_isel *isel, const struct cg_operand *dst, const struct cg_operand *src, uint64_t size, unsigned align);
struct cg_operand rv_object_address(struct rv_isel *isel, const struct ir_operand *base, int64_t offset, uint64_t size);
void rv_load_pieces(struct rv_isel *isel, cg_reg dst, const struct cg_operand *memory, unsigned size, unsigned align);
void rv_store_pieces(struct rv_isel *isel, const struct cg_operand *memory, cg_reg src, unsigned size, unsigned align);
void rv_emit_call(struct rv_isel *isel, const struct rv_call_request *request);

/*
 * The immediate of the atomic and fence instructions.
 *
 * RV_LR (operand 2), RV_SC (operand 3): RV_ATOMIC_WIDE selects the doubleword
 * form (the word form when clear), RV_ATOMIC_AQ and RV_ATOMIC_RL the ordering
 * bits.  RV_AMO (operand 3) adds the funct5 field above them.
 *
 * RV_FENCE (operand 0): the successor set in bits 0 to 3, the predecessor set
 * in bits 4 to 7 and the fence mode in bits 8 to 11 (RV_FENCE_FM_TSO with the
 * sets read and write on both sides is written as fence.tso).
 *
 * Values referenced: [RVISA] "A" Standard Extension (the funct5 values of the
 * AMO instructions) and "Memory-Ordering Instructions" (the set bits of FENCE).
 */
#define RV_ATOMIC_WIDE		1U
#define RV_ATOMIC_AQ		2U
#define RV_ATOMIC_RL		4U
#define RV_ATOMIC_FUNCT5_SHIFT	3U
#define RV_AMO_ADD		0U
#define RV_AMO_SWAP		1U
#define RV_AMO_XOR		4U
#define RV_AMO_OR		8U
#define RV_AMO_AND		12U

#define RV_FENCE_W		1U
#define RV_FENCE_R		2U
#define RV_FENCE_O		4U
#define RV_FENCE_I		8U
#define RV_FENCE_PRED_SHIFT	4U
#define RV_FENCE_FM_SHIFT	8U
#define RV_FENCE_FM_TSO		8U

#endif
