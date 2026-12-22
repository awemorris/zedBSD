/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The m68k target (68030 and 68040): the calling convention of the GNU m68k
 * ABI, the Motorola assembly text, the instruction encoder of the assembler
 * and the relocation arithmetic of the linker.
 *
 * The first half of this header declares the pure parts: nothing there
 * depends on the code generator's instruction selection or on the linker's
 * core, so the encoder, the calling convention and the relocation arithmetic
 * can be built and tested alone.  The second half declares the parts that
 * connect them to the driver: the code generator's table with its
 * instruction selection, frame and text output, the assembler's table and
 * the linker's table.
 *
 * The data registers d0..d7 hold integer values and the address registers
 * a0..a5 hold memory bases; a6 is the frame pointer and a7 the stack
 * pointer.  Floating point is the 68881/68882 and 68040 instruction set the
 * two have in common (or software helpers when soft_float is set), and the
 * floating point values live in frame slots; fp0 and fp1 are only the
 * temporaries of one instruction sequence.  long double is binary64 on this
 * target, so it never reaches the IR as a separate type.  The machine is big
 * endian: the first word of a 64-bit value is the high one.
 */

#ifndef ZCC_M68K_M68K_H
#define ZCC_M68K_M68K_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"

/*
 * Physical registers in the code generator's numbering.
 *
 * The hardware number of a data, address or floating point register is its
 * id less M68K_D0, M68K_A0 or M68K_FP0.  M68K_FPCR and M68K_PC appear only in
 * parsed assembly.
 */
enum m68k_reg {
	M68K_D0 = 1, M68K_D1, M68K_D2, M68K_D3, M68K_D4, M68K_D5, M68K_D6, M68K_D7,
	M68K_A0, M68K_A1, M68K_A2, M68K_A3, M68K_A4, M68K_A5, M68K_A6, M68K_A7,
	M68K_FP0, M68K_FP1, M68K_FP2, M68K_FP3, M68K_FP4, M68K_FP5, M68K_FP6, M68K_FP7,
	M68K_FPCR, M68K_PC,
	M68K_REG_LIMIT
};

/* Register classes (index into the cg_reg_class table). */
#define M68K_CLASS_DATA	0U	/* d0..d7: integer values */
#define M68K_CLASS_ADDR	1U	/* a0..a5: memory bases */

/*
 * Integer condition codes, numbered as the condition field of Bcc and Scc.
 */
enum m68k_cond {
	M68K_CC_T = 0, M68K_CC_F, M68K_CC_HI, M68K_CC_LS, M68K_CC_CC, M68K_CC_CS, M68K_CC_NE, M68K_CC_EQ,
	M68K_CC_VC, M68K_CC_VS, M68K_CC_PL, M68K_CC_MI, M68K_CC_GE, M68K_CC_LT, M68K_CC_GT, M68K_CC_LE
};

/*
 * The MIR opcodes of m68k (cg_inst.opcode).
 */
enum m68k_op {
	M68K_MOVE = 1, M68K_MOVEQ, M68K_MOVEA, M68K_LEA, M68K_PEA, M68K_CLR,
	M68K_ADD, M68K_ADDX, M68K_SUB, M68K_SUBX, M68K_AND, M68K_OR, M68K_EOR, M68K_NOT, M68K_NEG, M68K_NEGX,
	M68K_MULS, M68K_MULU, M68K_DIVS, M68K_DIVU, M68K_DIVSL, M68K_DIVUL,
	M68K_LSL, M68K_LSR, M68K_ASR, M68K_EXT, M68K_EXTB, M68K_SWAP,
	M68K_CMP, M68K_CMPA, M68K_TST, M68K_SCC,
	M68K_BCC, M68K_BRA, M68K_JMP_TABLE, M68K_JT_TARGET, M68K_BSR, M68K_JSR, M68K_RTS,
	M68K_LINK, M68K_UNLK, M68K_MOVEM, M68K_ALLOCA_ADDR, M68K_SP_ADJUST,
	/* floating point (hard float) */
	M68K_FMOVE, M68K_FARITH, M68K_FNEG, M68K_FCMP, M68K_FBCC, M68K_FSCC, M68K_FMOVE_FPCR,
	/* compare and swap (68020 and later) */
	M68K_CAS,
	/* illegal: no operands; the trap of __builtin_trap */
	M68K_ILLEGAL,
	M68K_OP_LIMIT
};

/*
 * The operations of the FARITH instruction, which is its first operand:
 * fp0 = fp0 op the second operand.
 */
enum m68k_farith {
	M68K_FARITH_ADD = 0, M68K_FARITH_SUB, M68K_FARITH_MUL, M68K_FARITH_DIV
};

/*
 * The floating point conditional predicates of FBCC and FSCC, numbered as the
 * predicate field of the instruction.
 *
 * Values referenced: [M68KPRM] 3.6 Table 3-23 (EQ 000001, OGT 000010, OGE 000011, OLT 000100, OLE 000101, NE 001110).
 */
enum m68k_fcc {
	M68K_FCC_EQ = 1, M68K_FCC_OGT, M68K_FCC_OGE, M68K_FCC_OLT, M68K_FCC_OLE,
	M68K_FCC_NE = 14
};

/*
 * Where one argument or the return value travels.
 */
struct m68k_arg_loc {
	uint64_t stack_offset;		/* argument only: from the first argument word (sp at the call, a6 + 8 in the callee) */
	uint64_t stack_size;		/* argument only: bytes reserved, a multiple of 4 */
	unsigned value_offset;		/* argument only: byte of the slot where the value starts: 3 for a char, 2 for a short, 4 - size for an aggregate of 1 to 3 bytes, else 0 */
	unsigned reg_count;		/* return value only: 0, 1 (d0) or 2 (d0:d1, the first four bytes in d0) */
	int in_fp0;			/* return value only: fp0 */
	int by_hidden_pointer;		/* return value only: the caller passes a buffer in a0 and the callee returns the address in d0 */
};

/*
 * The whole layout of one call or of one function's parameters.
 */
struct m68k_call_layout {
	unsigned arg_count;
	struct m68k_arg_loc *args;	/* arena */
	struct m68k_arg_loc ret;
	uint64_t stack_bytes;		/* argument area, a multiple of 4 */
};

/*
 * Assembler: parsed operands and the instruction encoder, callable without an
 * assembler (tests).
 */

/*
 * The operand size written after a dot, or none.
 *
 * In a branch, both M68K_SIZE_S and M68K_SIZE_B mean the 8-bit displacement;
 * in a floating point instruction M68K_SIZE_S is single precision.
 */
enum m68k_size {
	M68K_SIZE_NONE,
	M68K_SIZE_B,
	M68K_SIZE_W,
	M68K_SIZE_L,
	M68K_SIZE_S,
	M68K_SIZE_D,
	M68K_SIZE_X
};

/*
 * What one parsed assembly operand is.
 */
enum m68k_operand_kind {
	M68K_OPD_NONE,
	M68K_OPD_DREG,		/* number: dn */
	M68K_OPD_AREG,		/* number: an (sp is a7) */
	M68K_OPD_FREG,		/* number: fpn */
	M68K_OPD_FPCR,		/* %fpcr */
	M68K_OPD_DPAIR,		/* number and index_reg: dr:dq of divsl.l, divul.l, muls.l and mulu.l (number is the first written) */
	M68K_OPD_IMM,		/* expr: #value */
	M68K_OPD_REGLIST,	/* reglist: the registers of movem and fmovem, d0-d3/a2, or the control registers of fmovem.l, %fpcr/%fpsr */
	M68K_OPD_IND,		/* (an) */
	M68K_OPD_POSTINC,	/* (an)+ */
	M68K_OPD_PREDEC,	/* -(an) */
	M68K_OPD_DISP,		/* expr(an): the 16-bit displacement */
	M68K_OPD_INDEX,		/* (expr,an,xn.size*scale): the 8-bit displacement of the brief form or the base displacement of the full form */
	M68K_OPD_PC_DISP,	/* expr(pc): the 16-bit displacement */
	M68K_OPD_PC_INDEX,	/* (expr,pc,xn.size*scale) */
	M68K_OPD_ABS_W,		/* expr.w: absolute short address */
	M68K_OPD_ABS_L,		/* expr, expr.l: absolute long address */
	M68K_OPD_TARGET,	/* branch target expression, as in bra.l label */
	M68K_OPD_FPSR,		/* %fpsr */
	M68K_OPD_FPIAR,		/* %fpiar */
	M68K_OPD_FPAIR		/* number and index_reg: fpc:fps of fsincos (number is the first written, the cosine) */
};

/*
 * Registers of a register list (M68K_OPD_REGLIST): bits 0..7 are d0..d7,
 * bits 8..15 are a0..a7, bits 16..23 are fp0..fp7 and bits 24..26 are fpcr,
 * fpsr and fpiar.  The bit order does not depend on the addressing mode; the
 * encoder reverses it for -(an).
 */
#define M68K_REGLIST_DATA_SHIFT		0U
#define M68K_REGLIST_ADDR_SHIFT		8U
#define M68K_REGLIST_FLOAT_SHIFT	16U
#define M68K_REGLIST_CTRL_SHIFT		24U

/*
 * One parsed assembly operand.
 */
struct m68k_asm_operand {
	enum m68k_operand_kind kind;
	unsigned number;		/* DREG, AREG, FREG, the first register of DPAIR, and the base an of IND, POSTINC, PREDEC, DISP, INDEX: 0..7 */
	unsigned index_reg;		/* INDEX, PC_INDEX: 0..7 for d0..d7, 8..15 for a0..a7; DPAIR: the second data register, 0..7 */
	unsigned index_size;		/* INDEX, PC_INDEX: 2 (.w) or 4 (.l) */
	unsigned scale;			/* INDEX, PC_INDEX: 1, 2, 4 or 8 */
	uint32_t reglist;		/* REGLIST */
	struct as_expr expr;		/* IMM value, displacement, absolute address, TARGET */
};

/*
 * One parsed instruction, operands in the order written (source first,
 * destination last).
 */
struct m68k_asm_inst {
	const char *mnemonic;		/* without the size suffix, e.g. "move", "beq", "fmove" */
	enum m68k_size size;		/* the suffix after the dot, or M68K_SIZE_NONE */
	unsigned operand_count;
	struct m68k_asm_operand op[3];
};

/*
 * One field the encoder could not finish: a symbol or a value known only
 * later.  The instruction is a sequence of 16-bit words, so the field is at
 * an even offset except for the displacement byte of a short branch.
 */
struct m68k_enc_fixup {
	unsigned offset;		/* from the first byte of the instruction */
	unsigned size;			/* 1, 2 or 4 */
	int pc_relative;
	uint32_t reloc_type;		/* ZC_R_68K_* to emit when it stays unresolved */
	struct as_expr expr;		/* the operand's expression as written */
	int64_t pc_bias;		/* added for PC-relative fields: the distance from the PC base to the field, positive when the field is after it */
};

/*
 * The words and fixups of one encoded instruction, in the order they are
 * stored (each word big endian).
 */
#define M68K_ENC_MAX_WORDS	11U

struct m68k_encoded {
	uint16_t words[M68K_ENC_MAX_WORDS];
	unsigned word_count;
	unsigned fixup_count;
	struct m68k_enc_fixup fixups[2];
};

/*
 * Encodes one parsed instruction.
 *
 * Returns 0 with the words and the fields left to fix up, or -1 with
 * message set when no form of the mnemonic takes the operands.
 */
int m68k_encode(const struct m68k_asm_inst *inst, struct m68k_encoded *out, const char **message);

/*
 * Parses one operand (register, #immediate, register list, memory, branch
 * target): 0, or -1 after a diagnostic.
 */
int m68k_parse_operand(struct as_ctx *ctx, struct as_lexer *lex, struct m68k_asm_operand *operand);

/*
 * Writes the canonical text of an instruction: the mnemonic and the size
 * suffix, a space, then the operands separated by ",".  Returns 0, or -1 when
 * size is too small.
 */
int m68k_format_inst(const struct m68k_asm_inst *inst, char *text, size_t size);

/*
 * The hooks the assembler's core calls through struct as_target_ops.
 */

/*
 * Assembles one instruction: reads the operands from lex, encodes them and
 * hands the words and fixups to the assembler: 0, or -1 after a diagnostic.
 */
int m68k_as_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);

/*
 * Patches a fixup that resolved inside the object, or checks its range: 0
 * when patched, 1 to keep it as a relocation anyway, or -1 after a
 * diagnostic.
 */
int m68k_as_apply_fixup(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);

/*
 * Returns the modifier value of a name written after '@', or 0 when unknown;
 * this target has none, so the result is always 0.
 */
unsigned m68k_as_modifier(const char *name);

/*
 * Handles a target directive: 1 when handled, 0 when the name is not a
 * directive of this target, -1 after a diagnostic.
 */
int m68k_as_directive(struct as_ctx *ctx, const char *name, struct as_lexer *lex);

/*
 * Returns the ZC_R_68K_* type of a data relocation of size bytes (absolute or
 * PC-relative), or 0 when there is none.  The modifier is not used.
 */
uint32_t m68k_as_data_reloc(unsigned size, int pc_relative, unsigned modifier);

/*
 * Fills size bytes of padding in an executable section with the nop word
 * 0x4e71, big endian: 0, or -1 when size is odd.
 */
int m68k_as_fill_code(unsigned char *out, size_t size);

/*
 * Calling convention (m68k_abi.c)
 */

/*
 * Places the arguments and the return value of a call or of a function's
 * parameters on the stack.
 *
 * Every argument takes whole 4-byte words from the stack; an aggregate that
 * does not fit a register is returned in a buffer whose address the caller
 * passes in a0.  A floating point result is in fp0, or in d0 (d0:d1) when
 * soft_float is set.  The argument area is a multiple of 4 bytes.  The
 * argument array is allocated in arena.
 */
void m68k_layout_call(unsigned count, const enum ir_type *types, const struct ir_agg *const *aggs,
	enum ir_type ret_type, const struct ir_agg *ret_agg, int soft_float,
	struct zc_arena *arena, struct m68k_call_layout *layout);

/*
 * Returns the offset from a6 of the first variadic argument.
 */
uint64_t m68k_va_start_offset(const struct m68k_call_layout *layout);

/*
 * Returns the bytes one variadic argument of type takes: the promoted types
 * of an int or smaller take 4, a double or a long long takes 8, and an
 * aggregate takes its size rounded up to a multiple of 4 (an aggregate of
 * less than 4 bytes takes 4).
 */
uint64_t m68k_va_arg_size(enum ir_type type, const struct ir_agg *agg);

/*
 * Relocation arithmetic (m68k_reloc.c)
 */

/*
 * The inputs of one relocation.
 */
struct m68k_reloc_input {
	uint32_t type;			/* ZC_R_68K_* */
	uint64_t S, P;			/* symbol, place */
	int64_t A;			/* addend (already read by the ELF reader) */
};

/*
 * Computes the value of one relocation: 0 with the value and the size of the
 * field it is written to (1, 2 or 4 bytes), or -1 with message set for a type
 * that is not handled.
 */
int m68k_reloc_compute(const struct m68k_reloc_input *in, uint64_t *value, unsigned *field_size, const char **message);

/*
 * The tables the target layer registers: the code generator's
 * (m68k_isel.c), the assembler's (m68k_enc.c) and the linker's
 * (m68k_reloc.c).
 */
struct lk_target_ops;
extern const struct cg_target_ops m68k_cg_target_ops;
extern const struct as_target_ops m68k_as_target_ops;
extern const struct lk_target_ops m68k_lk_target_ops;

/*
 * Calling convention of a function (m68k_abi.c)
 */

/*
 * Places the parameters and the return value of an IR function as a caller
 * would have placed them: the types are taken from the function's parameter
 * list and m68k_layout_call does the placement.  Software floating point is
 * in force when the module's features say so.
 */
void m68k_layout_params(const struct ir_module *module, const struct ir_func *func, struct zc_arena *arena, struct m68k_call_layout *layout);

/*
 * Instruction selection (m68k_isel.c)
 */

/*
 * Lowers one IR function into MIR with virtual registers: the calling
 * convention, then each instruction: 0, or -1 after a diagnostic.
 */
int m68k_lower_function(struct cg_func *out, const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);

/*
 * Reports the uses, definitions, ties, fixed registers, clobbers and
 * terminator, call and copy flags of one MIR instruction.
 */
void m68k_operand_info(const struct cg_inst *inst, struct cg_operand_info *info);

/*
 * Appends the blocks one terminator can reach.
 */
void m68k_successors(const struct cg_inst *terminator, struct zc_vec *succs);

/*
 * The state of lowering one IR function into MIR, shared by the integer,
 * 64-bit pair and floating parts of instruction selection.
 */
struct m68k_isel {
	struct cg_func *out;
	const struct ir_module *module;
	const struct ir_func *func;
	struct zc_diag *diag;
	struct zc_arena *arena;
	int soft_float;			/* floating point values travel in data registers and the arithmetic is a call */
	cg_reg *vreg_map;		/* IR vreg -> cg virtual register, or CG_REG_NONE for a pair or a value in a frame slot */
	struct cg_pair_map pairs;	/* IR vreg -> the two registers of a 64-bit integer or a soft-float double */
	int32_t *fp_slot;		/* IR vreg -> the 8-byte slot of a hard-float value, or -1 */
	int32_t *slot_map;		/* IR slot -> cg slot */
	unsigned *use_count;		/* IR vreg -> number of uses in the function */
	uint32_t block_base;		/* MIR block of IR block 0 (1: block 0 is the entry block) */
	uint32_t current;		/* MIR block being appended to */
	struct m68k_call_layout params;	/* layout of the function's own parameters */
	cg_reg hidden_return;		/* vreg holding the caller's result buffer address (passed in a0), or CG_REG_NONE */
	uint64_t max_call_stack;	/* largest outgoing argument area */
	unsigned jump_table_count;
	const struct ir_inst **folded_address;	/* IR vreg -> the slotaddr or globaladdr folded into its one load or store, else NULL */
};

/*
 * 64-bit integers in register pairs (m68k_isel.c)
 */

/*
 * Lowers a 64-bit ADD, SUB or NEG: the low halves, then the high halves with
 * the carry or borrow.
 */
void m68k_pair_add(struct m68k_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a 64-bit SHL, LSHR or ASHR by a constant count.
 */
void m68k_pair_shift_imm(struct m68k_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a 64-bit comparison.  next is the following instruction, for a
 * comparison fused with its branch.
 */
void m68k_pair_compare(struct m68k_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);

/*
 * Lowers a 64-bit SEXT, ZEXT or TRUNC to or from a 32-bit value.
 */
void m68k_pair_extend(struct m68k_isel *isel, const struct ir_inst *inst);

/*
 * Floating point (m68k_fp.c)
 */

/*
 * Lowers a hardware floating point arithmetic or negation instruction: the
 * operands are loaded from their frame slots into fp0 and fp1, the result is
 * stored back to the slot of its register.
 */
void m68k_fp_arith(struct m68k_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a floating point comparison.  next is the following instruction,
 * for a comparison fused with its branch.
 */
void m68k_fp_compare(struct m68k_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);

/*
 * Lowers a conversion between integer and floating point, or between float
 * and double.
 */
void m68k_fp_convert(struct m68k_isel *isel, const struct ir_inst *inst);

/*
 * Lowers the negation of a software-floating value: the sign bit of a
 * float, or of the high word of a double, is flipped.
 */
void m68k_soft_fneg(struct m68k_isel *isel, const struct ir_inst *inst);

/*
 * Frame and spill code, assembly text (m68k_emit.c)
 */

/*
 * Appends the load or store of a physical register from or to a spill slot.
 */
void m68k_spill_code(struct cg_func *func, struct zc_vec *insts, cg_reg reg, unsigned reg_class, int32_t slot, int is_load);

/*
 * Lays out the frame of an allocated function: slot offsets from a6,
 * callee-saved saves, the outgoing argument area, prologue and epilogues.
 */
void m68k_finish_frame(struct cg_func *func);

/*
 * Writes one function's body as Motorola assembly: block labels,
 * instructions and jump tables.
 */
void m68k_emit_body(const struct cg_func *func, const struct ir_module *module, struct zc_buf *out);

/*
 * Returns the name of a register accessed with size bytes, without '%'.
 */
const char *m68k_register_name(cg_reg reg, unsigned size);

#endif
