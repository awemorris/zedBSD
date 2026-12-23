/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The i386 target: the System V Intel386 calling convention, the AT&T
 * assembly text, the instruction encoder of the assembler and the relocation
 * arithmetic of the linker.
 *
 * The first half of this header declares the pure parts: nothing there
 * depends on the code generator's instruction selection or on the linker's
 * core, so the encoder, the calling convention and the relocation arithmetic
 * can be built and tested alone.  The second half declares the parts that
 * connect them to the driver: the code generator's table with its instruction
 * selection, frame and text output, the assembler's table and the linker's
 * table.
 *
 * Only the 32-bit general registers are allocated.  Floating point is x87
 * (or software helpers when soft_float is set), and x87 values live in frame
 * slots.  long double is binary64 on this target, so it never reaches the IR
 * as a separate type.
 */

#ifndef ZCC_I386_I386_H
#define ZCC_I386_I386_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"

/*
 * Physical registers in the code generator's numbering.
 *
 * The hardware register number (the ModRM and +r encoding) is the id less
 * I386_EAX.
 */
enum i386_reg {
	I386_EAX = 1, I386_ECX, I386_EDX, I386_EBX, I386_ESP, I386_EBP, I386_ESI, I386_EDI,
	I386_REG_LIMIT
};

/* Register classes (index into the cg_reg_class table). */
#define I386_CLASS_GPR	0U	/* the only allocatable class; x87 values live in frame slots */

/*
 * Condition codes, numbered as the tttn field of Jcc and SETcc.
 */
enum i386_cond {
	I386_CC_O = 0, I386_CC_NO, I386_CC_B, I386_CC_AE, I386_CC_E, I386_CC_NE, I386_CC_BE, I386_CC_A,
	I386_CC_S, I386_CC_NS, I386_CC_P, I386_CC_NP, I386_CC_L, I386_CC_GE, I386_CC_LE, I386_CC_G
};

/*
 * The MIR opcodes of i386 (cg_inst.opcode).
 */
enum i386_op {
	I386_MOV = 1, I386_MOVSX, I386_MOVZX, I386_LEA,
	I386_ADD, I386_ADC, I386_SUB, I386_SBB, I386_AND, I386_OR, I386_XOR, I386_CMP, I386_TEST,
	I386_IMUL2, I386_IMUL3, I386_MUL1, I386_NEG, I386_NOT, I386_SHL, I386_SHR, I386_SAR, I386_SHLD, I386_SHRD,
	I386_CLTD, I386_IDIV, I386_DIV, I386_SETCC,
	I386_JCC, I386_JMP, I386_JMP_TABLE, I386_JT_TARGET, I386_CALL, I386_RET, I386_RET_POP,
	I386_PUSH, I386_POP, I386_ALLOCA_ADDR, I386_SP_ADJUST,
	/* x87 (hard float only) */
	I386_FLD, I386_FSTP, I386_FILD, I386_FISTP, I386_FARITH, I386_FCHS,
	I386_FUCOMPP, I386_FNSTSW_AX, I386_SAHF, I386_FUCOMIP, I386_FPOP, I386_FNSTCW, I386_FLDCW,
	/* PIC */
	I386_GOT_BASE,
	/* C11 atomics */
	I386_XCHG, I386_LOCK_XADD, I386_LOCK_CMPXCHG, I386_LOCK_CMPXCHG8B, I386_LOCK_ARITH,
	/*
	 * An 8-byte atomic access of a 586 or later, expanded when the text is
	 * written.  Operand 0 is an immediate, the kind: 0 load, 1 store,
	 * 2 exchange, 3 add, 4 subtract, 5 and, 6 or, 7 xor, 8 compare and
	 * exchange.  Operand 1 is the slot of the addresses: the object's at
	 * offset 0 and, for a compare and exchange, the expected value's at
	 * offset 4.  Then the slot of the 8-byte value (every kind but a load)
	 * and the slot of the result (every kind but a store): the old value
	 * of 8 bytes, or 0 or 1 in 4 bytes for a compare and exchange.
	 * Clobbers eax, ecx, edx, ebx and esi.
	 */
	I386_ATOMIC8,
	/* ud2: no operands; the trap of __builtin_trap */
	I386_UD2,
	/* An inline assembly statement: no operands; cg_inst.inline_asm describes it. */
	I386_ASM,
	I386_OP_LIMIT
};

/*
 * The operation of I386_FARITH (operand 0, an immediate): st(0) = st(0) op
 * memory, the memory operand a float or a double by its size.
 */
#define I386_FARITH_ADD	0
#define I386_FARITH_SUB	1
#define I386_FARITH_MUL	2
#define I386_FARITH_DIV	3

/*
 * Where one argument or the return value travels.
 */
struct i386_arg_loc {
	uint64_t stack_offset;		/* from the first argument word (esp at the call, ebp + 8 in the callee) */
	uint64_t stack_size;		/* bytes reserved, a multiple of 4 */
	unsigned reg_count;		/* return value: 0, 1 (eax) or 2 (edx:eax); argument: 0 (stack), 1 or 2 registers of regparm */
	unsigned reg_index;		/* argument in registers: the first, 0 (eax), 1 (edx) or 2 (ecx) */
	int in_x87;			/* return value only: st(0) */
	int by_hidden_pointer;		/* return value only: aggregate */
};

/*
 * The whole layout of one call or of one function's parameters.
 */
struct i386_call_layout {
	unsigned arg_count;
	struct i386_arg_loc *args;	/* arena */
	struct i386_arg_loc ret;
	uint64_t stack_bytes;		/* argument area, rounded to 16 */
	int callee_pops;		/* 4 when the callee pops the hidden pointer, else 0 */
	int hidden_in_register;		/* regparm: the hidden pointer is in eax */
	unsigned regs_used;		/* regparm: eax, edx and ecx in that order, the number that carry arguments */
};

/*
 * Assembler: parsed operands and the instruction encoder, callable without an
 * assembler (tests).
 */

/*
 * What one parsed assembly operand is.
 */
enum i386_operand_kind {
	I386_OPD_NONE,
	I386_OPD_REG,		/* reg, size: 1, 2 or 4 */
	I386_OPD_ST,		/* x87 register st(st_index) */
	I386_OPD_IMM,		/* expr */
	I386_OPD_MEM,		/* base, index, scale, expr (displacement) */
	I386_OPD_TARGET,	/* branch or call target expression (rel16 or rel32) */
	I386_OPD_SREG,		/* segment register: reg holds the hardware number 0..5 (es cs ss ds fs gs) */
	I386_OPD_CREG		/* control register: reg holds the number (0, 2, 3 or 4) */
};

/*
 * One parsed assembly operand.
 */
struct i386_asm_operand {
	enum i386_operand_kind kind;
	cg_reg reg;			/* REG: I386_EAX..I386_EDI; SREG and CREG: the register's number */
	unsigned size;			/* REG: 1, 2 or 4; others 0 (taken from the mnemonic) */
	int high_byte;			/* REG of size 1: %ah %ch %dh %bh (hardware numbers 4..7) */
	unsigned st_index;		/* ST: st(i) */
	cg_reg base;			/* MEM: CG_REG_NONE or a GPR (a 16-bit address uses bx, bp, si, di) */
	cg_reg index;			/* MEM: CG_REG_NONE or a GPR other than esp */
	unsigned addr_bits;		/* MEM: 16 or 32 by the size of the registers written, 0 when it has none */
	unsigned scale;			/* MEM: 1, 2, 4, 8 */
	struct as_expr expr;		/* IMM value, MEM displacement, TARGET */
	int indirect;			/* '*' before a register or memory operand of call/jmp */
	unsigned segment;		/* MEM: 0, or one of I386_SEGMENT_* for "%es:" and the others */
};

/* The segment override of a memory operand: the hardware number of the segment register plus one. */
#define I386_SEGMENT_ES	1U
#define I386_SEGMENT_CS	2U
#define I386_SEGMENT_SS	3U
#define I386_SEGMENT_DS	4U
#define I386_SEGMENT_FS	5U
#define I386_SEGMENT_GS	6U

/*
 * One parsed instruction, operands in AT&T order (source first, destination
 * last).
 */
struct i386_asm_inst {
	const char *mnemonic;		/* exactly as written, e.g. "movl", "jae" */
	int lock;			/* "lock" written before the mnemonic */
	unsigned rep;			/* a repeat prefix written before the mnemonic: 0, 0xF3 (rep, repe, repz) or 0xF2 (repne, repnz) */
	unsigned operand_bits;		/* the operand size data16 or data32 written before the mnemonic sets: 16 or 32; 0 when none */
	unsigned address_bits;		/* the address size addr16 or addr32 written before the mnemonic sets: 16 or 32; 0 when none */
	unsigned code_bits;		/* the mode the instruction is written in: 16 or 32; 0 is 32 */
	int gcc16;			/* code_bits is 16 and a bare call, ret and the like are 32-bit (the mode of .code16gcc) */
	int relax_short;		/* an immediate that may end up a constant of a signed byte is written in the short form; 0, the wide form (the assembler's relax request decides) */
	unsigned operand_count;
	struct i386_asm_operand op[3];
};

/*
 * One field the encoder could not finish: a symbol or a value known only
 * later.  The fields and their meaning are those of struct x64_enc_fixup,
 * and flags those of struct as_fixup.
 */
struct i386_enc_fixup {
	unsigned offset;		/* from the first byte of the instruction */
	unsigned size;			/* 1, 2 or 4 */
	int pc_relative;
	uint32_t reloc_type;		/* ZC_R_386_* to emit when it stays unresolved */
	struct as_expr expr;		/* the operand's expression as written */
	int64_t pc_bias;		/* added for PC-relative fields: -(bytes from the field to the end of the instruction) */
	unsigned flags;			/* AS_FIXUP_FOLD_ONLY for a field that holds only a number, or 0 */
};

/*
 * The bytes and fixups of one encoded instruction.
 */
struct i386_encoded {
	unsigned char bytes[15];
	unsigned length;
	unsigned fixup_count;
	struct i386_enc_fixup fixups[2];
};

/* Modifiers after '@' (i386_as_modifier). */
#define I386_MOD_PLT		1U
#define I386_MOD_GOT		2U
#define I386_MOD_GOTOFF		3U
#define I386_MOD_NTPOFF		4U
#define I386_MOD_GOTNTPOFF	5U
#define I386_MOD_TLSGD		6U
#define I386_MOD_DTPOFF		7U
#define I386_MOD_INDNTPOFF	8U

/*
 * Encodes one parsed instruction.
 *
 * Returns 0 with the bytes and the fields left to fix up, or -1 with
 * message set when no form of the mnemonic takes the operands.
 */
int i386_encode(const struct i386_asm_inst *inst, struct i386_encoded *out, const char **message);

/*
 * Parses one AT&T operand (register, $immediate, memory, branch target):
 * 0, or -1 after a diagnostic.
 */
int i386_parse_operand(struct as_ctx *ctx, struct as_lexer *lex, struct i386_asm_operand *operand);

/*
 * Writes the canonical text of an instruction: the mnemonic, a tab, then the
 * operands separated by ", ".  Returns 0, or -1 when size is too small.
 */
int i386_format_inst(const struct i386_asm_inst *inst, char *text, size_t size);

/*
 * The hooks the assembler's core calls through struct as_target_ops.
 */

/*
 * Assembles one instruction: reads the operands from lex, encodes them and
 * hands the bytes and fixups to the assembler: 0, or -1 after a diagnostic.
 */
int i386_as_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);

/*
 * Patches a fixup that resolved inside the object, or checks its range: 0
 * when patched, 1 to keep it as a relocation anyway, or -1 after a
 * diagnostic.
 */
int i386_as_apply_fixup(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);

/*
 * Returns the I386_MOD_* value of a name written after '@', or 0 when unknown.
 */
unsigned i386_as_modifier(const char *name);

/*
 * Handles a target directive: 1 when handled, 0 when the name is not a
 * directive of this target, -1 after a diagnostic.
 */
int i386_as_directive(struct as_ctx *ctx, const char *name, struct as_lexer *lex);

/*
 * Returns the ZC_R_386_* type of a data relocation of size bytes (with a
 * modifier, or PC-relative), or 0 when there is none.
 */
uint32_t i386_as_data_reloc(unsigned size, int pc_relative, unsigned modifier);

/*
 * Fills size bytes of padding in an executable section with no-operation
 * instructions: 0, or -1 when size cannot be filled.
 */
int i386_as_fill_code(unsigned char *out, size_t size);

/*
 * Fills size bytes of padding in an executable section with the no-operation
 * instructions of the mode in force (the longer ones of the 16-bit mode among
 * them): 0, or -1 when size cannot be filled.
 */
int i386_as_fill_code_at(struct as_ctx *ctx, unsigned char *out, size_t size);

/*
 * Calling convention (i386_abi.c)
 */

/*
 * Places the arguments and the return value of a call or of a function's
 * parameters on the stack.
 *
 * Every argument takes whole 4-byte words; an aggregate return value takes a
 * hidden pointer that the callee pops.  A floating-point result is in st(0),
 * or in eax (edx:eax) when soft_float is set.  The argument area is a
 * multiple of 16 bytes, which is more than the convention asks for.  The argument array is allocated in arena.
 */
void i386_layout_call(unsigned count, const enum ir_type *types, const struct ir_agg *const *aggs,
	enum ir_type ret_type, const struct ir_agg *ret_agg, int soft_float,
	struct zc_arena *arena, struct i386_call_layout *layout);

/*
 * Returns the offset from ebp of the first variadic argument.
 */
uint64_t i386_va_start_offset(const struct i386_call_layout *layout);

/*
 * Moves the first arguments of a layout into eax, edx and ecx by regparm(count).
 */
void i386_layout_regparm(struct i386_call_layout *layout, const enum ir_type *types, const struct ir_agg *const *aggs, unsigned count);

/*
 * Returns the bytes one variadic argument of type takes, rounded up to a
 * multiple of 4.
 */
uint64_t i386_va_arg_size(enum ir_type type, const struct ir_agg *agg);

/*
 * Relocation arithmetic (i386_reloc.c)
 */

/*
 * The inputs of one relocation.
 */
struct i386_reloc_input {
	uint32_t type;			/* ZC_R_386_* */
	uint64_t S, P, GOT, G;		/* symbol, place, GOT start, the symbol's GOT slot address */
	int64_t A;			/* addend (already sign-extended by the ELF reader) */
	int is_static;			/* 1 for ET_EXEC: PLT32 resolves to the symbol */
};

/*
 * Computes the value of one relocation: 0 with the value and the size of the
 * field it is written to (1, 2 or 4 bytes), or -1 with message set for a type
 * that is not handled.
 */
int i386_reloc_compute(const struct i386_reloc_input *in, uint64_t *value, unsigned *field_size, const char **message);

/*
 * The tables the target layer registers: the code generator's (i386_isel.c,
 * for code that may use every general register, and for code that keeps ebx
 * as the global offset table pointer), the assembler's (i386_enc.c) and the
 * linker's (i386_reloc.c).
 */
struct lk_target_ops;
extern const struct cg_target_ops i386_cg_target_ops;
extern const struct cg_target_ops i386_cg_target_ops_pic;
extern const struct as_target_ops i386_as_target_ops;
extern const struct lk_target_ops i386_lk_target_ops;

/*
 * Calling convention of a function (i386_abi.c)
 */

/*
 * Places the parameters and the return value of an IR function as a caller
 * would have placed them: the types are taken from the function's parameter
 * list and i386_layout_call does the placement.  Software floating point is
 * in force when the module's features say so.
 */
void i386_layout_params(const struct ir_module *module, const struct ir_func *func, struct zc_arena *arena, struct i386_call_layout *layout);

/*
 * Instruction selection (i386_isel.c)
 */

/*
 * Lowers one IR function into MIR with virtual registers: the calling
 * convention, then each instruction: 0, or -1 after a diagnostic.
 */
int i386_lower_function(struct cg_func *out, const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);

/*
 * Reports the uses, definitions, ties, fixed registers, clobbers and
 * terminator, call and copy flags of one MIR instruction.
 */
void i386_operand_info(const struct cg_inst *inst, struct cg_operand_info *info);

/*
 * Appends the blocks one terminator can reach.
 */
void i386_successors(const struct cg_inst *terminator, struct zc_vec *succs);

/*
 * The state of lowering one IR function into MIR, shared by the integer,
 * 64-bit pair and floating parts of instruction selection.
 */
struct i386_isel {
	struct cg_func *out;
	const struct ir_module *module;
	const struct ir_func *func;
	struct zc_diag *diag;
	struct zc_arena *arena;
	int soft_float;			/* floating-point values travel in general registers and the arithmetic is a call */
	int pic;			/* ebx holds the global offset table pointer */
	cg_reg *vreg_map;		/* IR vreg -> cg virtual register, or CG_REG_NONE for a pair or a value in a frame slot */
	struct cg_pair_map pairs;	/* IR vreg -> the two registers of a 64-bit integer or a soft-float double */
	int32_t *fp_slot;		/* IR vreg -> the 8-byte slot of a hard-float value, or -1 */
	int32_t *slot_map;		/* IR slot -> cg slot */
	unsigned *use_count;		/* IR vreg -> number of uses in the function */
	uint32_t block_base;		/* MIR block of IR block 0 (1: block 0 is the entry block) */
	uint32_t current;		/* MIR block being appended to */
	struct i386_call_layout params;	/* layout of the function's own parameters */
	cg_reg hidden_return;		/* vreg holding the caller's result address, or CG_REG_NONE */
	uint64_t max_call_stack;	/* largest outgoing argument area */
	unsigned jump_table_count;
	const struct ir_inst **folded_address;	/* IR vreg -> the slotaddr or globaladdr folded into its one load or store, else NULL */
};

/*
 * 64-bit integers in register pairs (i386_pair.c)
 */

/*
 * Lowers a 64-bit ADD, SUB or NEG: the low halves, then the high halves with
 * the carry or borrow.
 */
void i386_pair_add(struct i386_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a 64-bit SHL, LSHR or ASHR by a constant count.
 */
void i386_pair_shift_imm(struct i386_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a 64-bit comparison.  next is the following instruction, for a
 * comparison fused with its branch.
 */
void i386_pair_compare(struct i386_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);

/*
 * Lowers a 64-bit SEXT, ZEXT or TRUNC to or from a 32-bit value.
 */
void i386_pair_extend(struct i386_isel *isel, const struct ir_inst *inst);

/*
 * Floating point (i386_x87.c)
 */

/*
 * Lowers an x87 arithmetic or negation instruction: the operands are loaded
 * from their frame slots, the result is stored back and the x87 stack is left
 * empty.
 */
void i386_x87_arith(struct i386_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a floating-point comparison.  next is the following instruction,
 * for a comparison fused with its branch.
 */
void i386_x87_compare(struct i386_isel *isel, const struct ir_inst *inst, const struct ir_inst *next);

/*
 * Lowers a conversion between integer and floating point, or between float
 * and double.
 */
void i386_x87_convert(struct i386_isel *isel, const struct ir_inst *inst);

/*
 * Lowers the negation of a software-floating value: the sign bit of a
 * float, or of the high word of a double, is flipped.
 */
void i386_soft_fneg(struct i386_isel *isel, const struct ir_inst *inst);

/*
 * Frame and spill code, assembly text (i386_emit.c)
 */

/*
 * Appends the load or store of a physical register from or to a spill slot.
 */
void i386_spill_code(struct cg_func *func, struct zc_vec *insts, cg_reg reg, unsigned reg_class, int32_t slot, int is_load);

/*
 * Lays out the frame of an allocated function: slot offsets from ebp,
 * callee-saved saves, the outgoing argument area, prologue and epilogues.
 */
void i386_finish_frame(struct cg_func *func);

/*
 * Writes one function's body as AT&T assembly: block labels, instructions
 * and jump tables.
 */
void i386_emit_body(const struct cg_func *func, const struct ir_module *module, struct zc_buf *out);

/*
 * Returns the AT&T name of a register accessed with size bytes, without '%'.
 */
const char *i386_register_name(cg_reg reg, unsigned size);

/*
 * Writes an inline assembly statement: nothing for an empty text; else a
 * tab, the text (expanded unless basic: %% is one %, and an optional
 * modifier k, w, b or c and an operand number write that operand) and a
 * newline unless the text already ends with one.
 */
void i386_emit_asm(const struct cg_asm *inline_asm, struct zc_buf *out);

#endif
