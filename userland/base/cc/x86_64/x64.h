/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The x86_64 target: the System V AMD64 calling convention, instruction
 * selection into MIR, SSE floating point for float and double and x87 for
 * long double, the AT&T assembly text, and the instruction encoder of the
 * assembler.
 *
 * long double values never live in x87 registers across instructions:
 * each operation loads its operands from memory, computes and stores the
 * result.  Code is always position independent: external data goes
 * through the GOT and external calls through the PLT.
 */

#ifndef ZCC_X86_64_X64_H
#define ZCC_X86_64_X64_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"

/*
 * Physical registers in the code generator's numbering.
 *
 * The general registers are numbered so that the hardware register number
 * (the ModRM and REX encoding) is the id less X64_RAX; the XMM registers so
 * that it is the id less X64_XMM0.
 */
enum x64_reg {
	X64_RAX = 1, X64_RCX, X64_RDX, X64_RBX, X64_RSP, X64_RBP, X64_RSI, X64_RDI,
	X64_R8, X64_R9, X64_R10, X64_R11, X64_R12, X64_R13, X64_R14, X64_R15,
	X64_XMM0, X64_XMM1, X64_XMM2, X64_XMM3, X64_XMM4, X64_XMM5, X64_XMM6, X64_XMM7,
	X64_XMM8, X64_XMM9, X64_XMM10, X64_XMM11, X64_XMM12, X64_XMM13, X64_XMM14, X64_XMM15,
	X64_RIP,		/* only as a memory base in parsed assembly; never allocated */
	X64_REG_LIMIT
};

/* Register classes (index into the cg_reg_class table). */
#define X64_CLASS_GPR	0U
#define X64_CLASS_XMM	1U

/*
 * Condition codes, numbered as the tttn field of Jcc and SETcc.
 */
/*
 * Condition codes, numbered as the tttn field of Jcc and SETcc.
 */
enum x64_cond {
	X64_CC_O = 0, X64_CC_NO = 1, X64_CC_B = 2, X64_CC_AE = 3,
	X64_CC_E = 4, X64_CC_NE = 5, X64_CC_BE = 6, X64_CC_A = 7,
	X64_CC_S = 8, X64_CC_NS = 9, X64_CC_P = 10, X64_CC_NP = 11,
	X64_CC_L = 12, X64_CC_GE = 13, X64_CC_LE = 14, X64_CC_G = 15
};

/*
 * The MIR opcodes of x86_64 (cg_inst.opcode). Their operand forms and def/use
 * are what x64_operand_info reports.
 */
enum x64_op {
	X64_MOV = 1, X64_MOVABS, X64_MOVSX, X64_MOVZX, X64_ZEXT32, X64_ZERO, X64_LEA,
	X64_ADD, X64_SUB, X64_AND, X64_OR, X64_XOR, X64_CMP, X64_TEST,
	X64_IMUL2, X64_IMUL3, X64_NEG, X64_NOT, X64_SHL, X64_SHR, X64_SAR,
	X64_CQTO, X64_CLTD, X64_IDIV, X64_DIV, X64_SETCC,
	X64_JCC, X64_JMP, X64_JMP_TABLE, X64_JT_TARGET, X64_CALL, X64_RET,
	X64_PUSH, X64_POP, X64_ALLOCA_ADDR,
	X64_MOVSS, X64_MOVSD, X64_MOVAPS, X64_MOVQ_TO_GPR, X64_MOVQ_TO_XMM,
	X64_ADDSS, X64_ADDSD, X64_SUBSS, X64_SUBSD, X64_MULSS, X64_MULSD, X64_DIVSS, X64_DIVSD,
	X64_UCOMISS, X64_UCOMISD, X64_XMM_ZERO,
	X64_CVTSI2SS, X64_CVTSI2SD, X64_CVTTSS2SI, X64_CVTTSD2SI, X64_CVTSS2SD, X64_CVTSD2SS,
	X64_FLD, X64_FSTP, X64_FILD, X64_FISTP, X64_FARITH, X64_FCHS, X64_FUCOMIP, X64_FPOP,
	X64_FNSTCW, X64_FLDCW,
	/* Atomics and thread-local storage for C11 (selected only by the C11 lowering). */
	X64_XCHG, X64_LOCK_XADD, X64_LOCK_CMPXCHG, X64_LOCK_ADD, X64_LOCK_AND, X64_LOCK_OR, X64_LOCK_XOR,
	X64_MFENCE, X64_TLS_GD, X64_FS_BASE,
	/* An inline assembly statement: no operands; cg_inst.inline_asm describes it. */
	X64_ASM,
	/* ud2: no operands; the trap of __builtin_trap */
	X64_UD2,
	/* One-operand 64-bit mul/imul (rax * op[2] -> rdx:rax). */
	X64_MUL1, X64_IMUL1,
	X64_OP_LIMIT
};

/* X64_FARITH's operation (operand 0, an immediate). */
#define X64_FARITH_ADD	0
#define X64_FARITH_SUB	1
#define X64_FARITH_MUL	2
#define X64_FARITH_DIV	3

/*
 * The calling-convention classes of one eightbyte.
 */
enum x64_class {
	X64_CLASS_NO_CLASS,
	X64_CLASS_INTEGER,
	X64_CLASS_SSE,
	X64_CLASS_SSEUP,
	X64_CLASS_X87,
	X64_CLASS_X87UP,
	X64_CLASS_COMPLEX_X87,
	X64_CLASS_MEMORY
};

/*
 * The classification of one argument or return value.
 */
struct x64_classification {
	unsigned eightbyte_count;	/* 1 or 2 when in registers or st(0); 0 for void and for MEMORY */
	enum x64_class classes[2];
	int in_memory;			/* class MEMORY */
	int is_x87;			/* long double: X87 + X87UP; an argument in memory, a result in st(0) */
	int is_complex_x87;		/* long double _Complex: COMPLEX_X87; an argument in memory, a result with the real part in st(0) and the imaginary part in st(1) */
};

/*
 * Where one eightbyte of a value travels.
 */
struct x64_part {
	cg_reg reg;			/* X64_RDI ... X64_XMM7, or CG_REG_NONE when on the stack */
	uint64_t value_offset;		/* 0 or 8: which eightbyte of the value */
	unsigned size;			/* bytes of the value in this eightbyte: 1..8 */
	int is_sse;
};

/*
 * Where one argument (or the return value) travels.
 */
struct x64_arg_loc {
	unsigned part_count;		/* 0 when wholly on the stack */
	struct x64_part parts[2];
	int on_stack;
	uint64_t stack_offset;		/* from the first stack argument (rsp at the call, rbp + 16 in the callee) */
	uint64_t stack_size;		/* bytes reserved, a multiple of 8 */
	int by_hidden_pointer;		/* return value only: MEMORY class, caller passes the address in rdi */
	int in_x87;			/* return value only: st(0) */
	int in_x87_pair;		/* return value only: long double _Complex, the real part in st(0) and the imaginary part in st(1) */
	int by_reference;		/* Microsoft convention, aggregate argument: a copy made by the caller is passed by its address, which takes one slot (a register part of 8 bytes, or 8 bytes on the stack) */
};

/*
 * The whole layout of one call or of one function's parameters.
 */
struct x64_call_layout {
	unsigned arg_count;
	struct x64_arg_loc *args;	/* arena */
	struct x64_arg_loc ret;
	unsigned gp_used;		/* general registers used by arguments (hidden pointer included) */
	unsigned sse_used;		/* XMM registers used by arguments */
	uint64_t stack_bytes;		/* argument area size, a multiple of 16 */
	uint64_t stack_align;		/* largest alignment of an argument on the stack, 0 when none is */
	unsigned gp_mask;		/* Microsoft convention: bit i is set when slot i (rcx, rdx, r8, r9) carries an argument */
	unsigned sse_mask;		/* Microsoft convention: bit i is set when slot i (xmm0 to xmm3) carries an argument */
};

/*
 * Calling convention and frame (x64_abi.c)
 */

/*
 * Classifies a scalar of type: INTEGER for I8 to I64, SSE for F32 and F64,
 * X87 and X87UP for F80, no eightbyte for VOID.
 */
void x64_classify_scalar(enum ir_type type, struct x64_classification *out);

/*
 * Classifies an aggregate by its leaves with the eightbyte merge rules
 * of the AMD64 psABI (parameter passing, classification).
 */
void x64_classify_agg(const struct ir_agg *agg, struct x64_classification *out);

/*
 * Places the arguments and the return value of a call or of a function's
 * parameters in registers and on the stack.
 *
 * An aggregate goes wholly in registers or wholly on the stack; a MEMORY
 * return value takes a hidden pointer in rdi.  The argument area is a
 * multiple of 16 bytes.  The argument array is allocated in arena.
 */
void x64_layout_call(unsigned count, const enum ir_type *types, const struct ir_agg *const *aggs, enum ir_type ret_type, const struct ir_agg *ret_agg, struct zc_arena *arena, struct x64_call_layout *layout);

/*
 * Places the arguments and the return value of a call or of a function's
 * parameters by the Microsoft x64 convention.
 *
 * The first four slots (the hidden result pointer, when there is one, counts
 * as slot 0) are rcx, rdx, r8, r9 or, for a float or double, xmm0 to xmm3 by
 * position; later slots are 8 bytes each on the stack above the 32 bytes of
 * shadow space, so stack_bytes is never below 32.  An aggregate of 1, 2, 4
 * or 8 bytes travels as an integer, any other size by the address of a copy
 * (by_reference).  The arguments from fixed_count on (a variadic or
 * unprototyped call) that are floating point are also put in the integer
 * register of their slot.  A result of 1, 2, 4 or 8 bytes is in rax, a float
 * or double in xmm0, any other aggregate through a hidden pointer in rcx that
 * comes back in rax.  gp_mask and sse_mask of the layout say which slots
 * hold an argument in each kind of register.
 */
void x64_layout_call_ms(unsigned count, const enum ir_type *types, const struct ir_agg *const *aggs, unsigned fixed_count, enum ir_type ret_type, const struct ir_agg *ret_agg, struct zc_arena *arena, struct x64_call_layout *layout);

/*
 * The bit of cg_func.target_flags that says a function is entered by the
 * Microsoft x64 convention: its frame saves rsi, rdi and xmm6 to xmm15.
 */
#define X64_FUNC_MS_ABI	1U

/*
 * The bit of cg_func.target_flags that says a function keeps to the general
 * registers (-mgeneral-regs-only): a function of the Microsoft convention
 * then saves no vector register, since none is touched.
 */
#define X64_FUNC_GENERAL_REGS_ONLY	2U

/*
 * Lays out the frame of an allocated function: slot offsets from rbp,
 * callee-saved saves, the outgoing argument area, prologue and epilogues.
 */
void x64_finish_frame(struct cg_func *func);

/*
 * Appends the load or store of a physical register from or to a spill slot.
 */
void x64_spill_code(struct cg_func *func, struct zc_vec *insts, cg_reg reg, unsigned reg_class, int32_t slot, int is_load);

/*
 * Appends a lea instruction that computes memory's effective address into reg.
 */
void x64_address_code(struct cg_func *func, struct zc_vec *insts, cg_reg reg, const struct cg_operand *memory);

/*
 * Instruction selection (x64_isel.c)
 */

/*
 * Lowers one IR function into MIR with virtual registers: the calling
 * convention, then each instruction: 0, or -1 after a diagnostic.
 */
int x64_lower_function(struct cg_func *out, const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);

/*
 * Reports the uses, definitions, ties, fixed registers, clobbers and
 * terminator, call and copy flags of one MIR instruction.
 */
void x64_operand_info(const struct cg_inst *inst, struct cg_operand_info *info);

/*
 * Appends the blocks one terminator can reach.
 */
void x64_successors(const struct cg_inst *terminator, struct zc_vec *succs);

/*
 * Assembly text (x64_emit.c)
 */

/*
 * Writes one function's body as AT&T assembly: block labels, instructions
 * and jump tables.
 */
void x64_emit_body(const struct cg_func *func, const struct ir_module *module, struct zc_buf *out);

/*
 * Returns the AT&T name of a register accessed with size bytes, without '%'.
 */
const char *x64_register_name(cg_reg reg, unsigned size);

/*
 * Returns the AT&T mnemonic of an instruction with its size suffix.
 */
const char *x64_mnemonic(const struct cg_inst *inst);

/*
 * Writes an inline assembly statement: nothing for an empty text; else a
 * tab, the text (expanded unless basic: %% is one %, and an optional
 * modifier k, q, w, b or c and an operand number write that operand) and
 * a newline unless the text already ends with one.
 */
void x64_emit_asm(const struct cg_asm *inline_asm, struct zc_buf *out);

/* The tables the target layer registers (x64_isel.c defines the first, x64_enc.c the second). */
extern const struct cg_target_ops x64_cg_target_ops;
extern const struct as_target_ops x64_as_target_ops;

/* x64_enc.c: the instruction encoder, callable without an assembler (tests). */

/*
 * What one parsed assembly operand is.
 */
enum x64_operand_kind {
	X64_OPD_REG,		/* reg, size: 1, 2, 4, 8 GPR; 16 XMM; 10 for an x87 st(i) */
	X64_OPD_IMM,		/* expr */
	X64_OPD_MEM,		/* base, index, scale, expr (displacement) */
	X64_OPD_TARGET		/* branch or call target expression (rel32) */
};

/*
 * One parsed assembly operand.
 */
struct x64_asm_operand {
	enum x64_operand_kind kind;
	cg_reg reg;			/* X64_OPD_REG; X64_RAX..X64_XMM15, or an x87 index in st_index */
	unsigned st_index;		/* st(i) for x87 register operands; reg = CG_REG_NONE */
	unsigned size;			/* REG: register size; others: 0 (taken from the mnemonic) */
	cg_reg base;			/* MEM: CG_REG_NONE, a GPR, or X64_RIP */
	unsigned address_size;		/* MEM: 0 for a 64-bit base or none; 4 for (%esi) and the like; 2 for (%dx), which only the port instructions take */
	cg_reg index;			/* MEM: CG_REG_NONE or a GPR other than rsp */
	unsigned scale;			/* MEM: 1, 2, 4, 8 */
	struct as_expr expr;		/* IMM value, MEM displacement, TARGET */
	int indirect;			/* '*' before a register or memory operand of call/jmp */
	unsigned segment;		/* MEM: 0, X64_SEGMENT_FS for "%fs:" (C17 TLS), X64_SEGMENT_GS for "%gs:" (a kernel's per-CPU data), or another X64_SEGMENT_* */
};

#define X64_SEGMENT_FS	1U
#define X64_SEGMENT_GS	2U
#define X64_SEGMENT_ES	3U
#define X64_SEGMENT_CS	4U
#define X64_SEGMENT_SS	5U
#define X64_SEGMENT_DS	6U

/*
 * One parsed instruction, operands in AT&T order (source first, destination
 * last).
 */
struct x64_asm_inst {
	const char *mnemonic;		/* exactly as written, e.g. "movq", "cvtsi2sdq", "jae" */
	int lock;			/* "lock" written before the mnemonic (C17 atomics) */
	unsigned char rep;		/* 0, or the 0xF3 of rep, repe and repz or the 0xF2 of repne and repnz before a string instruction, a near return, nop, bsf or bsr */
	int rex64;			/* "rex64" written before the mnemonic: the W bit of REX is set */
	unsigned prefix_count;		/* how many bytes prefixes has */
	unsigned char prefixes[3];	/* the bytes of data16, addr32 and one segment register written before the mnemonic, in their order */
	unsigned operand_count;
	struct x64_asm_operand op[3];
};

/*
 * One field the encoder could not finish: a symbol or a value known only
 * later.
 */
struct x64_enc_fixup {
	unsigned offset;		/* from the first byte of the instruction */
	unsigned size;			/* 1, 4 or 8 */
	int pc_relative;
	uint32_t reloc_type;		/* R_X86_64_* to emit when it stays unresolved */
	struct as_expr expr;		/* the operand's expression as written */
	int64_t pc_bias;		/* added for PC-relative fields: -(bytes from the field to the end of the instruction) */
};

/*
 * The bytes and fixups of one encoded instruction.
 */
struct x64_encoded {
	unsigned char bytes[15];
	unsigned length;
	unsigned fixup_count;
	struct x64_enc_fixup fixups[2];
};


/*
 * Encodes one parsed instruction.
 *
 * Returns 0 with the bytes and the fields left to fix up, or -1 with
 * message set when no form of the mnemonic takes the operands.
 */
int x64_encode(const struct x64_asm_inst *inst, struct x64_encoded *out, const char **message);

/*
 * Parses one AT&T operand (register, $immediate, memory, branch target):
 * 0, or -1 after a diagnostic.
 */
int x64_parse_operand(struct as_ctx *ctx, struct as_lexer *lex, struct x64_asm_operand *operand);

/*
 * Base, index, scale and displacement folded into one memory instruction.
 */
struct x64_mem_form {
	ir_vreg base;
	ir_vreg index;
	unsigned scale;			/* 0 when not folded; else 1, 2, 4, or 8 */
	int64_t disp;
};

/*
 * The state of lowering one IR function into MIR, shared by the integer and
 * floating parts of instruction selection.
 */
struct x64_isel {
	struct cg_func *out;
	const struct ir_module *module;
	const struct ir_func *func;
	struct zc_diag *diag;
	struct zc_arena *arena;
	cg_reg *vreg_map;		/* IR vreg -> cg virtual register (GPR or XMM), or CG_REG_NONE for F80 */
	int32_t *f80_slot;		/* IR vreg -> cg slot of a long double value, or -1 */
	int32_t *slot_map;		/* IR slot -> cg slot */
	unsigned *use_count;		/* IR vreg -> number of uses in the function */
	unsigned *def_count;		/* IR vreg -> number of definitions in the function */
	unsigned char *vreg_widths;	/* IR vreg -> upper bound on nonzero low bits (1..64), or NULL */
	uint32_t block_base;		/* MIR block of IR block 0 (1: block 0 is the entry block) */
	uint32_t current;		/* MIR block being appended to */
	uint32_t *block_inst_base;	/* IR block index -> starting flat instruction index */
	uint32_t current_inst_id;	/* flat index of the IR instruction currently being lowered */
	struct x64_call_layout params;	/* layout of the function's own parameters */
	cg_reg hidden_return;		/* vreg holding the caller's result address, or CG_REG_NONE */
	int32_t save_area_slot;		/* variadic register save area, or -1 */
	uint64_t max_call_stack;	/* largest outgoing argument area */
	unsigned jump_table_count;
	const struct ir_inst **folded_address;	/* IR vreg -> the slotaddr or globaladdr that defines it when its one use is the address of a load or store and is folded into it, else NULL */
	struct x64_mem_form *mem_form;	/* flat IR instruction index -> folded base + index * scale + disp */
	unsigned char *folded_inst;	/* flat IR instruction index -> 1 when folded and not emitted */
	const struct ir_inst **folded_load;	/* flat IR instruction index -> IR_LOAD folded into it, else NULL */
	uint32_t *folded_load_id;	/* flat IR instruction index -> flat index of that IR_LOAD */
};

/*
 * Returns the MIR memory operand for a LOAD or STORE at inst_id, using its
 * folded base + index * scale + disp form when present.
 */
struct cg_operand x64_load_store_address(struct x64_isel *isel, const struct ir_inst *inst, uint32_t inst_id, unsigned size);

/*
 * Floating point (x64_fp.c)
 */

/*
 * Lowers one floating-point instruction: SSE for F32 and F64, x87 through
 * memory for F80.  next is the following instruction, for a comparison
 * fused with its branch.
 */
void x64_fp_lower(struct x64_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);

/*
 * Puts a long double _Complex return value on the x87 stack ([X64] 3.2.3,
 * returning of values, rule 8): loads the imaginary part (16 bytes into
 * object) and then the real part (offset 0), so st(0) is the real part and
 * st(1) the imaginary part.  object is the memory operand of the value's
 * first byte (size ignored).  Called by the lowering of IR_RET when the
 * return layout has in_x87_pair.
 */
void x64_fp_complex_return(struct x64_isel *isel, const struct cg_operand *object);

/*
 * Takes a long double _Complex call result off the x87 stack: stores st(0)
 * as the real part at offset 0 of result and then the new st(0) as the
 * imaginary part at offset 16, popping both, so the x87 stack is empty
 * afterwards even when nobody uses the result.  result is the memory
 * operand of the result object.  Called by the lowering of IR_CALL when the
 * call layout's return has in_x87_pair.
 */
void x64_fp_complex_call_result(struct x64_isel *isel, const struct cg_operand *result);

#endif
