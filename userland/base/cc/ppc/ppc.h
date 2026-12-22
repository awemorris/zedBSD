/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PowerPC targets, 32-bit (p32_) and 64-bit (p64_, ELF V2): the register
 * and MIR numbering the two share, the instruction encoder of the assembler,
 * the calling conventions and the relocation arithmetic of the linker.
 *
 * The 32-bit and the 64-bit implementations have the same instruction
 * encodings (the 64-bit one adds the doubleword instructions), so the encoder
 * and the text output are shared and take a mode.  The calling conventions
 * and the relocation arithmetic differ and are separate.
 *
 * The first part of this header declares the pure parts: nothing in it
 * depends on the code generator's instruction selection or on the linker's
 * core, so the encoder, the calling conventions and the relocation arithmetic
 * can be built and tested alone.  The second part, from "The tables the
 * target layer registers", is the connection to the code generator, the
 * assembler and the linker.
 *
 * Registers r1..r31 and f0..f31 are numbered below 64 because the register
 * allocator records the used callee-saved registers in a 64-bit mask.  r0 is
 * never allocated, so it comes after them.
 */

#ifndef ZCC_PPC_PPC_H
#define ZCC_PPC_PPC_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"

/*
 * Physical registers in the code generator's numbering.
 *
 * The hardware number of a general register is its id; that of a floating
 * point register is the id less PPC_F0.
 */
enum ppc_reg {
	PPC_R1 = 1, PPC_R2, PPC_R3, PPC_R4, PPC_R5, PPC_R6, PPC_R7, PPC_R8,
	PPC_R9, PPC_R10, PPC_R11, PPC_R12, PPC_R13, PPC_R14, PPC_R15, PPC_R16,
	PPC_R17, PPC_R18, PPC_R19, PPC_R20, PPC_R21, PPC_R22, PPC_R23, PPC_R24,
	PPC_R25, PPC_R26, PPC_R27, PPC_R28, PPC_R29, PPC_R30, PPC_R31,
	PPC_F0 = 32, PPC_F1, PPC_F2, PPC_F3, PPC_F4, PPC_F5, PPC_F6, PPC_F7,
	PPC_F8, PPC_F9, PPC_F10, PPC_F11, PPC_F12, PPC_F13, PPC_F14, PPC_F15,
	PPC_F16, PPC_F17, PPC_F18, PPC_F19, PPC_F20, PPC_F21, PPC_F22, PPC_F23,
	PPC_F24, PPC_F25, PPC_F26, PPC_F27, PPC_F28, PPC_F29, PPC_F30, PPC_F31,
	PPC_R0 = 64,		/* hardware 0; never allocated */
	PPC_LR, PPC_CTR, PPC_XER,
	PPC_CR0, PPC_CR1, PPC_CR2, PPC_CR3, PPC_CR4, PPC_CR5, PPC_CR6, PPC_CR7,
	PPC_REG_LIMIT
};

/* Register classes (index into the cg_reg_class table). */
#define PPC_CLASS_GPR	0U
#define PPC_CLASS_FPR	1U

/*
 * The callee-saved registers, as the masks of cg_reg_class.callee_saved: r14
 * to r31 and f14 to f31 (the two classes number their registers by the same
 * ids).
 */
#define PPC_GPR_CALLEE_SAVED	((uint64_t)0x3FFFFU << PPC_R14)
#define PPC_FPR_CALLEE_SAVED	((uint64_t)0x3FFFFU << PPC_F14)

/*
 * The conditions a compare in a CR field supports: the bit of the field and
 * whether a branch is taken when it is set or clear.
 */
enum ppc_cond {
	PPC_CC_LT, PPC_CC_GE, PPC_CC_GT, PPC_CC_LE, PPC_CC_EQ, PPC_CC_NE, PPC_CC_UN, PPC_CC_NU
};

/*
 * The MIR opcodes of PowerPC (cg_inst.opcode).  Operand sizes 4 and 8 choose
 * the word and the doubleword form of the integer operations.
 */
enum ppc_op {
	/* integer */
	PPC_LI = 1, PPC_LIS, PPC_ADDI, PPC_ADDIS, PPC_ADD, PPC_ADDC, PPC_ADDE, PPC_ADDZE,
	PPC_SUBF, PPC_SUBFC, PPC_SUBFE, PPC_SUBFZE, PPC_SUBFIC, PPC_NEG,
	PPC_MULL, PPC_MULLI, PPC_MULHWU, PPC_DIVS, PPC_DIVU,
	PPC_AND, PPC_ANDC, PPC_OR, PPC_XOR, PPC_NOR, PPC_ANDI_DOT, PPC_ORI, PPC_ORIS, PPC_XORI, PPC_XORIS,
	PPC_SL, PPC_SR, PPC_SRA, PPC_SRAI, PPC_RLWINM, PPC_RLWIMI, PPC_RLDICL, PPC_RLDICR,
	PPC_EXTSB, PPC_EXTSH, PPC_EXTSW, PPC_MR,
	PPC_CMP, PPC_CMPL, PPC_CMPI, PPC_CMPLI,
	PPC_SETCC,		/* operands: destination, CR field (0 or 1), enum ppc_cond */
	PPC_CROR,		/* cror bt, ba, bb: floating point less-or-equal and greater-or-equal on cr1 */
	/* memory: D or DS form with a 16-bit displacement, X form indexed */
	PPC_LOAD, PPC_STORE, PPC_LOADX, PPC_STOREX, PPC_STU,
	PPC_LFS, PPC_LFD, PPC_STFS, PPC_STFD,
	/* control */
	PPC_B, PPC_BC, PPC_BL, PPC_BCTR, PPC_BCTRL, PPC_BLR, PPC_MTCTR, PPC_MFLR, PPC_MTLR,
	PPC_JMP_TABLE, PPC_JT_TARGET, PPC_CR6_SET, PPC_CR6_CLEAR, PPC_TOC_RESTORE, PPC_NOP_AFTER_CALL,
	PPC_ALLOCA_ADDR,
	PPC_GOT_BASE,		/* r30 = _GLOBAL_OFFSET_TABLE_ (bcl, mflr, addis, addi): operand: the destination, r30 */
	PPC_PCREL_ADDR,		/* dest = the address of a symbol plus an addend, as the distance from the place (bcl, mflr, addis, addi): operands: the destination, the symbol */
	/* floating point (hard float) */
	PPC_FADD, PPC_FSUB, PPC_FMUL, PPC_FDIV, PPC_FNEG, PPC_FABS, PPC_FMR, PPC_FCMPU, PPC_FRSP,
	PPC_FCTIWZ, PPC_FCTIDZ, PPC_FCFID,
	/* C11 atomics */
	PPC_LWARX, PPC_STWCX, PPC_LDARX, PPC_STDCX, PPC_SYNC, PPC_LWSYNC, PPC_ISYNC,
	PPC_TRAP,		/* trap (tw 31,0,0): no operands */
	/*
	 * The reservation loops, one pseudo-instruction each that the text writer expands, so that no spill code can
	 * come between the load-and-reserve and the store-conditional.  They work in fixed registers.
	 *
	 * PPC_ATOMIC_RMW_LOOP imm: imm is the operation (an enum ir_rmw_op) | access size (4 or 8) << 8; reads r3 (the
	 * address) and r4 (the operand), writes r5 (the old value), destroys r6, r7, r8 and cr0.
	 *
	 * PPC_CMPXCHG_LOOP imm: imm is the access size (4 or 8); reads r3 (the address), r4 (the expected value) and r5
	 * (the new value), writes r6 (the value found), destroys r7, r8 and cr0.
	 */
	PPC_ATOMIC_RMW_LOOP, PPC_CMPXCHG_LOOP,
	PPC_OP_LIMIT
};

/*
 * The word size the shared instruction selection works in.
 */
struct ppc_variant {
	unsigned word;				/* 4 (32-bit) or 8 (64-bit) */
	const struct zc_target *target;
};

/*
 * Assembler: parsed operands and the instruction encoder, callable without an
 * assembler (tests).
 */

/*
 * Which instruction set the encoder accepts and which relocation numbers it
 * emits.
 */
enum ppc_mode {
	PPC_MODE_32,
	PPC_MODE_64
};

/*
 * What one parsed assembly operand is.
 */
enum ppc_operand_kind {
	PPC_OPD_NONE,
	PPC_OPD_GPR,		/* number */
	PPC_OPD_FPR,		/* number */
	PPC_OPD_CR,		/* number: the field, 0..7 */
	PPC_OPD_EXPR,		/* expr: an immediate, a branch target or a CR bit */
	PPC_OPD_MEM		/* expr (the displacement) and base */
};

/*
 * One parsed assembly operand.
 */
struct ppc_asm_operand {
	enum ppc_operand_kind kind;
	unsigned number;		/* GPR, FPR: 0..31; CR: field 0..7 */
	struct as_expr expr;		/* EXPR: value; MEM: the displacement */
	unsigned base;			/* MEM: rA, 0..31 (0 reads as the value 0) */
	int has_argument;		/* EXPR: a call target followed by "(sym@tlsgd)" */
	struct as_expr argument;	/* EXPR with has_argument: the symbol of the thread-local variable, modifier PPC_MOD_TLSGD */
};

/*
 * One parsed instruction, operands in the order written (destination first).
 */
struct ppc_asm_inst {
	const char *mnemonic;		/* exactly as written, e.g. "addi", "bne" */
	unsigned operand_count;
	struct ppc_asm_operand op[5];	/* rlwinm takes five */
};

/*
 * The shape of a field a relocation or a fixup writes.
 */
enum ppc_field {
	PPC_FIELD_NONE,		/* no field: a marker relocation that writes nothing */
	PPC_FIELD_WORD32,	/* four bytes, big endian */
	PPC_FIELD_DWORD64,	/* eight bytes, big endian */
	PPC_FIELD_HALF16,	/* the low half of an instruction word, or a data halfword */
	PPC_FIELD_HALF16DS,	/* half16 with the low two bits kept (DS form) */
	PPC_FIELD_LOW24,	/* the LI field of b and bl, bits 6..29 */
	PPC_FIELD_LOW14		/* the BD field of bc, bits 16..29 */
};

/*
 * One field the encoder could not finish: a symbol or a value known only
 * later.
 */
struct ppc_enc_fixup {
	unsigned offset;		/* from the first byte of the instruction: 2 for a half16 field (big endian), 0 otherwise */
	enum ppc_field field;
	uint32_t reloc_type;		/* ZC_R_PPC_* or ZC_R_PPC64_* by mode, to emit when it stays unresolved */
	struct as_expr expr;		/* the operand's expression as written */
	int pc_relative;
};

/*
 * The word and the fixups of one encoded instruction.  An instruction has
 * one field to fix up, except a call that names a thread-local variable
 * (bl f(x@tlsgd)), which has two: the marker first, then the call target.
 * A marker has the field PPC_FIELD_NONE and writes nothing.
 */
struct ppc_encoded {
	uint32_t word;
	unsigned fixup_count;
	struct ppc_enc_fixup fixups[2];
};

/*
 * Modifiers after '@' (ppc_as_modifier), numbered in this order.
 */
#define PPC_MOD_L		1U
#define PPC_MOD_H		2U
#define PPC_MOD_HA		3U
#define PPC_MOD_HIGHER		4U
#define PPC_MOD_HIGHERA		5U
#define PPC_MOD_HIGHEST		6U
#define PPC_MOD_HIGHESTA	7U
#define PPC_MOD_GOT		8U
#define PPC_MOD_GOT_L		9U
#define PPC_MOD_GOT_H		10U
#define PPC_MOD_GOT_HA		11U
#define PPC_MOD_TOC		12U
#define PPC_MOD_TOC_L		13U
#define PPC_MOD_TOC_H		14U
#define PPC_MOD_TOC_HA		15U
#define PPC_MOD_PLT		16U
#define PPC_MOD_LOCALENTRY	17U
#define PPC_MOD_TPREL		18U
#define PPC_MOD_TPREL_L		19U
#define PPC_MOD_TPREL_H		20U
#define PPC_MOD_TPREL_HA	21U
#define PPC_MOD_GOT_TPREL	22U
#define PPC_MOD_GOT_TPREL_L	23U
#define PPC_MOD_GOT_TPREL_HA	24U
#define PPC_MOD_GOT_TLSGD	25U
#define PPC_MOD_GOT_TLSGD_L	26U
#define PPC_MOD_GOT_TLSGD_HA	27U
#define PPC_MOD_TLS		28U
#define PPC_MOD_TLSGD		29U

/*
 * Encodes one parsed instruction.
 *
 * Returns 0 with the word and the field left to fix up, or -1 with message
 * set when no form of the mnemonic takes the operands in this mode.
 */
int ppc_encode(const struct ppc_asm_inst *inst, enum ppc_mode mode, struct ppc_encoded *out, const char **message);

/*
 * Parses one operand (register, immediate expression, displacement and base,
 * CR field): 0, or -1 after a diagnostic.
 */
int ppc_parse_operand(struct as_ctx *ctx, struct as_lexer *lex, struct ppc_asm_operand *operand);

/*
 * Writes the canonical text of an instruction: the mnemonic, a tab, then the
 * operands separated by ",".  Returns 0, or -1 when size is too small.
 */
int ppc_format_inst(const struct ppc_asm_inst *inst, enum ppc_mode mode, char *text, size_t size);

/*
 * The hooks the assembler's core calls through struct as_target_ops.
 */

/*
 * Assembles one instruction in the given mode: reads the operands from lex,
 * encodes them and hands the word and the fixup to the assembler: 0, or -1
 * after a diagnostic.
 */
int ppc_as_instruction_mode(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex, enum ppc_mode mode);

/*
 * The same in the 32-bit mode.
 */
int p32_as_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);

/*
 * The same in the 64-bit mode.
 */
int p64_as_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);

/*
 * Patches a fixup that resolved inside the object, or checks its range: 0
 * when patched, 1 to keep it as a relocation anyway, or -1 after a
 * diagnostic.
 */
int ppc_as_apply_fixup(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);

/*
 * Returns the PPC_MOD_* value of a name written after '@', or 0 when unknown.
 */
unsigned ppc_as_modifier(const char *name);

/*
 * Handles a target directive: 1 when handled, 0 when the name is not a
 * directive of this target, -1 after a diagnostic.
 */
int ppc_as_directive(struct as_ctx *ctx, const char *name, struct as_lexer *lex);

/*
 * Returns the ZC_R_PPC_* type of a data relocation of size bytes (with a
 * modifier, or PC-relative), or 0 when there is none.
 */
uint32_t p32_as_data_reloc(unsigned size, int pc_relative, unsigned modifier);

/*
 * The same with the ZC_R_PPC64_* types.
 */
uint32_t p64_as_data_reloc(unsigned size, int pc_relative, unsigned modifier);

/*
 * Fills size bytes of padding in an executable section with the trap word
 * 0x7fe00008, big endian: 0, or -1 when size is not a multiple of 4.
 */
int ppc_as_fill_code(unsigned char *out, size_t size);

/*
 * Field insertion shared by the encoder's fixups and the linker (ppc_bits.c,
 * which the assembler, the linker and the compiler all contain).
 */

/*
 * Writes a 16-bit or a 32-bit value into place, most significant byte first.
 */
void ppc_put_be16(unsigned char *place, uint32_t value);
void ppc_put_be32(unsigned char *place, uint32_t value);

/*
 * Reads a 16-bit or a 32-bit value from place, most significant byte first.
 */
uint32_t ppc_get_be16(const unsigned char *place);
uint32_t ppc_get_be32(const unsigned char *place);

/*
 * Writes value into the field of the given shape at place, big endian.
 *
 * Returns 0, or -1 with message set when value is out of range for the field
 * or misaligned (the DS, low24 and low14 fields need a multiple of 4).
 */
int ppc_field_put(unsigned char *place, enum ppc_field field, uint64_t value, const char **message);

/*
 * The 16-bit halves of a value used by the relocation expressions: #lo is
 * bits 0..15, #hi is bits 16..31 and #ha is bits 16..31 adjusted for the sign
 * of the low half.
 */
int64_t ppc_lo(uint64_t x);
int64_t ppc_hi(uint64_t x);
int64_t ppc_ha(uint64_t x);

/*
 * #higher is bits 32..47 and #highest is bits 48..63; #highera and #highesta
 * are adjusted for the sign of the part below.
 */
uint64_t ppc_higher(uint64_t x);
uint64_t ppc_highera(uint64_t x);
uint64_t ppc_highest(uint64_t x);
uint64_t ppc_highesta(uint64_t x);

/*
 * Calling convention, 64-bit (p64_abi.c)
 */

/*
 * One piece of an argument or of the return value passed in a register.
 */
struct p64_part {
	unsigned reg;			/* hardware number */
	int is_fpr;
	uint64_t value_offset;		/* from the start of the value */
	unsigned size;
};

/*
 * Where one argument or the return value travels.
 */
struct p64_arg_loc {
	unsigned part_count;
	struct p64_part parts[8];
	int in_psa;			/* the value, or its tail, is in the parameter save area */
	uint64_t psa_offset;
	uint64_t psa_size;
	int by_hidden_pointer;		/* return value only: aggregate returned through r3 */
	int also_in_gpr;		/* a floating point value of a variadic call is also in a general register */
};

/*
 * The whole layout of one call or of one function's parameters.
 */
struct p64_call_layout {
	unsigned arg_count;
	struct p64_arg_loc *args;	/* arena */
	struct p64_arg_loc ret;
	unsigned gpr_used;
	unsigned fpr_used;
	uint64_t psa_bytes;
};

/*
 * Places the arguments and the return value of a call or of a function's
 * parameters by the 64-bit ELF V2 rules.
 *
 * fixed_count is the number of named parameters of a variadic function;
 * unprototyped is nonzero for a call with no prototype.  The argument array
 * is allocated in arena.
 */
void p64_layout_call(unsigned count, const enum ir_type *types, const struct ir_agg *const *aggs, unsigned fixed_count, int unprototyped,
	enum ir_type ret_type, const struct ir_agg *ret_agg, struct zc_arena *arena, struct p64_call_layout *layout);

/*
 * Returns 1 when agg is a homogeneous floating-point aggregate of 1..8
 * members, setting the member type and count, else 0.
 */
int p64_hfa(const struct ir_agg *agg, enum ir_type *member_type, unsigned *member_count);

/*
 * Calling convention, 32-bit (p32_abi.c)
 */

/*
 * Where one argument or the return value travels.
 */
struct p32_arg_loc {
	unsigned reg_count;		/* registers used: 0, 1 or 2 */
	unsigned reg;			/* hardware number of the first */
	int is_fpr;
	int on_stack;
	uint64_t stack_offset;		/* from the start of the parameter area */
	uint64_t stack_size;
	int by_reference;		/* an aggregate: a pointer to the caller's copy is passed */
	int by_hidden_pointer;		/* return value only: aggregate returned through r3 */
};

/*
 * The whole layout of one call or of one function's parameters.
 */
struct p32_call_layout {
	unsigned arg_count;
	struct p32_arg_loc *args;	/* arena */
	struct p32_arg_loc ret;
	unsigned gpr_used;
	unsigned fpr_used;
	uint64_t param_bytes;
	int sets_cr6;			/* a variadic or unprototyped call: set bit 6 of cr1 */
};

/*
 * Places the arguments and the return value of a call or of a function's
 * parameters by the 32-bit System V rules.
 *
 * fixed_count and unprototyped are as for p64_layout_call.  The argument
 * array is allocated in arena.
 */
void p32_layout_call(unsigned count, const enum ir_type *types, const struct ir_agg *const *aggs, unsigned fixed_count, int unprototyped,
	enum ir_type ret_type, const struct ir_agg *ret_agg, struct zc_arena *arena, struct p32_call_layout *layout);

/*
 * The 32-bit va_list is one structure of this size: the byte offsets of the
 * next general register index, the next floating point register index, the
 * overflow argument area pointer and the register save area pointer.
 */
#define P32_VA_LIST_SIZE	12U
#define P32_VA_GPR_OFFSET	0U
#define P32_VA_FPR_OFFSET	1U
#define P32_VA_OVERFLOW_OFFSET	4U
#define P32_VA_SAVE_OFFSET	8U

/*
 * Relocation arithmetic (p64_reloc.c, p32_reloc.c)
 */

/*
 * The inputs of one relocation.
 */
struct ppc_reloc_input {
	uint32_t type;			/* ZC_R_PPC_* or ZC_R_PPC64_* */
	uint64_t S, P, GOT, TOC, G;	/* symbol, place, GOT start, TOC base, the symbol's GOT slot address */
	int64_t A;			/* addend (already read by the ELF reader) */
	unsigned local_entry_offset;	/* 64-bit: the symbol's local entry point offset from st_other */
	int is_static;			/* 1 for ET_EXEC: PLT-relative calls resolve to the symbol */
};

/*
 * Computes the value of one 64-bit relocation: 0 with the value and the shape
 * of the field it is written to, or -1 with message set for a type that is
 * not handled.
 */
int p64_reloc_compute(const struct ppc_reloc_input *in, uint64_t *value, enum ppc_field *field, const char **message);

/*
 * The same for the 32-bit relocation types.
 */
int p32_reloc_compute(const struct ppc_reloc_input *in, uint64_t *value, enum ppc_field *field, const char **message);

/*
 * The tables the target layer registers: the code generator's (p32_isel.c
 * and p64_isel.c; the 32-bit one has a second table for position-independent
 * code, which keeps r30 for the global offset table pointer), the
 * assembler's (ppc_enc.c) and the linker's (p32_reloc.c and p64_reloc.c).
 */
struct lk_target_ops;
extern const struct cg_target_ops p32_cg_target_ops;
extern const struct cg_target_ops p32_cg_target_ops_pic;
extern const struct cg_target_ops p64_cg_target_ops;
extern const struct as_target_ops p32_as_target_ops;
extern const struct as_target_ops p64_as_target_ops;
extern const struct lk_target_ops p32_lk_target_ops;
extern const struct lk_target_ops p64_lk_target_ops;

/*
 * Instruction selection, the shared core (ppc_isel.c)
 */

/*
 * The state of lowering one IR function into MIR, shared by the shared core
 * and by the 32-bit and the 64-bit parts of instruction selection.
 */
struct ppc_isel {
	struct cg_func *out;
	const struct ir_module *module;
	const struct ir_func *func;
	struct zc_diag *diag;
	struct zc_arena *arena;
	struct ppc_variant variant;	/* the word size and the target the selection works for */
	int pic;			/* 32-bit only: r30 holds the global offset table pointer */
	cg_reg *vreg_map;		/* IR vreg -> cg virtual register, or CG_REG_NONE for a pair or a value in a frame slot */
	struct cg_pair_map pairs;	/* 32-bit only: IR vreg -> the two registers of a 64-bit integer */
	int32_t *slot_map;		/* IR slot -> cg slot */
	unsigned *use_count;		/* IR vreg -> number of uses in the function */
	uint32_t block_base;		/* MIR block of IR block 0 (1: block 0 is the entry block) */
	uint32_t current;		/* MIR block being appended to */
	union {
		struct p32_call_layout p32;
		struct p64_call_layout p64;
	} params;			/* layout of the function's own parameters, by the variant */
	cg_reg hidden_return;		/* vreg holding the caller's result address, or CG_REG_NONE */
	uint64_t max_call_stack;	/* largest outgoing parameter area */
	int has_alloca;			/* the function has a dynamic stack allocation: r31 is the frame base */
	int is_variadic;		/* the function takes a variable argument list: the register parameters are saved */
	unsigned jump_table_count;
	const struct ir_inst *fused_compare;	/* the comparison whose result the next conditional branch consumes, or NULL */
	const struct ir_inst **folded_address;	/* IR vreg -> the address computation folded into its one load or store, else NULL */
	void (*symbol_address)(struct ppc_isel *isel, cg_reg dest, uint32_t symbol, int64_t offset);	/* puts the address of a symbol plus offset in dest: set by the CPU's lowering, called by the shared core for a symbol operand */
};

/*
 * Lowers one IR function into MIR with virtual registers: the calling
 * convention, then each instruction: 0, or -1 after a diagnostic.  One
 * function for each CPU, over the shared core.
 */
int p32_lower_function(struct cg_func *out, const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);
int p64_lower_function(struct cg_func *out, const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);

/*
 * Reports the uses, definitions, ties, fixed registers, clobbers and
 * terminator, call and copy flags of one MIR instruction.
 */
void ppc_operand_info(const struct cg_inst *inst, struct cg_operand_info *info);

/*
 * Appends the blocks one terminator can reach.
 */
void ppc_successors(const struct cg_inst *terminator, struct zc_vec *succs);

/*
 * Lowers an integer instruction of at most the word size: arithmetic, logic,
 * shifts, extensions and comparisons (a comparison is remembered in
 * isel->fused_compare when a conditional branch follows it).
 */
void ppc_isel_word_op(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a load or a store.
 */
void ppc_isel_load_store(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a branch, conditional or not, and the return.
 */
void ppc_isel_branch(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a switch: the range check, the table of block-relative offsets and
 * the indirect branch.
 */
void ppc_isel_switch(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Makes the virtual register hold an integer constant of size bytes: 0 or 1
 * to 5 instructions by the value.
 */
cg_reg ppc_isel_constant(struct ppc_isel *isel, uint64_t value, unsigned size);

/*
 * Lowers a floating-point arithmetic, comparison, negation, extension or
 * truncation instruction.
 */
void ppc_isel_fp_op(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Lowers an atomic load, store or read-modify-write, a compare-and-exchange or
 * a fence: the barriers its memory order needs and, for the last two, the
 * reservation loop.
 */
void ppc_isel_atomic(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Moves a float or a double (size 4 or 8) between the floating register fpr
 * and memory of an alignment below 4, a word at a time through an aligned
 * slot; memory reaches all size bytes.  is_load is 1 to read the memory.
 */
void ppc_isel_unaligned_float(struct ppc_isel *isel, cg_reg fpr, struct cg_operand memory, unsigned size, int is_load);

/*
 * Instruction selection of the 32-bit CPU (p32_isel.c, p32_fp.c)
 */

/*
 * Lowers a 64-bit integer instruction in a register pair: the carry chains
 * of add, subtract and negate, the halves of the logic, constant shifts,
 * comparisons and extensions.
 */
void p32_isel_pair(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a call: the argument registers, the sixth bit of cr1 of a variable
 * argument call, the branch and the result.
 */
void p32_isel_call(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Lowers the address of a global symbol: the high and low halves, or the slot
 * of the global offset table in position-independent code.
 */
void p32_isel_address(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a conversion between integer and floating point.
 */
void p32_fp_convert(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Appends the load or store of a physical register from or to a spill slot.
 */
void p32_spill_code(struct cg_func *func, struct zc_vec *insts, cg_reg reg, unsigned reg_class, int32_t slot, int is_load);

/*
 * Lays out the frame of an allocated function: slot offsets, saves of the
 * callee-saved registers, prologue and epilogues.
 */
void p32_finish_frame(struct cg_func *func);

/*
 * Instruction selection of the 64-bit CPU (p64_isel.c, p64_fp.c)
 */

/*
 * Lowers the entry of a function: the global entry that sets r2 from r12,
 * the local entry and the parameters.
 */
void p64_isel_entry(struct ppc_isel *isel);

/*
 * Lowers a call: the argument registers, the branch with the nop after it, or
 * the indirect call through r12 with the saving and the restoring of r2.
 */
void p64_isel_call(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Lowers the address of a global symbol relative to the TOC pointer.
 */
void p64_isel_address(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Lowers a conversion between integer and floating point.
 */
void p64_fp_convert(struct ppc_isel *isel, const struct ir_inst *inst);

/*
 * Appends the load or store of a physical register from or to a spill slot.
 */
void p64_spill_code(struct cg_func *func, struct zc_vec *insts, cg_reg reg, unsigned reg_class, int32_t slot, int is_load);

/*
 * Lays out the frame of an allocated function: slot offsets, saves of the
 * callee-saved registers, prologue and epilogues.
 */
void p64_finish_frame(struct cg_func *func);

/*
 * Assembly text (ppc_emit.c), shared by both CPUs
 */

/*
 * Writes one function's body as assembly: block labels, instructions with
 * the extended mnemonics, long conditional branches rewritten, and jump
 * tables.
 */
void ppc_emit_body(const struct cg_func *func, const struct ir_module *module, struct zc_buf *out);

/*
 * Returns the name of a register without the '%' (r3, f1, cr0, lr, ctr,
 * xer); size is not used.
 */
const char *ppc_register_name(cg_reg reg, unsigned size);

#endif
