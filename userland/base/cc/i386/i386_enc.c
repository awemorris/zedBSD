/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The i386 instruction encoder of the assembler: AT&T operands into
 * prefixes, opcode, ModRM, SIB, displacement and immediate, from a table of
 * forms grouped by mnemonic, the fixups of fields that hold symbols, and the
 * canonical text of an instruction.
 *
 * The encoder works in the mode the instruction is written in: 32-bit code
 * (the default), 16-bit code, or 16-bit code of the compiler that writes the
 * bare call, ret and the like with 32-bit operands (.code16gcc).  A call to a
 * label is rel32 in 32-bit code and rel16 in 16-bit code; a jump to a label is
 * the same unless the assembler's relaxation says that the label is local, in
 * the same section and near enough, and then it is the two-byte form with rel8
 * (loop and jcxz have no other form).  64-bit code (.code64) is the x86_64
 * encoder's, which gives the fields it leaves to the linker the i386
 * relocations.  The
 * encoder takes every instruction of every processor level (486: bswap,
 * xadd, cmpxchg; 586: cmpxchg8b; 686: cmov, fcomip, fucomip); the compiler
 * keeps to the level it was asked for.
 *
 * An instruction is written in this order: a repeat prefix, a segment
 * override, the address-size prefix, the operand-size prefix, the LOCK
 * prefix, the opcode, the ModRM byte, the SIB byte, the displacement and
 * the immediate.  The operand-size prefix is written when the size of the
 * operand is not the size of the mode, the address-size prefix when the
 * registers of a memory operand are not those of the mode; a memory operand
 * without registers has the size of the mode.  A form is chosen by trying
 * the forms of the mnemonic in table order and taking the first whose
 * operands accept what was written, so the order of the forms decides the
 * encoding, as it does in the LLVM assembler: the accumulator forms (04, 05,
 * A8, A9, the moves to and from an absolute address A0 to A3, the exchange
 * 90+r), the one-byte increment and decrement (40+r, 48+r), the shift by one
 * (D0, D1) and INT3 are written when they exist; an immediate that fits a
 * signed byte takes the 83 /n ib form of the arithmetic group before the
 * accumulator form with a wide immediate; a register-to-register move or
 * arithmetic instruction puts the source in the ModRM reg field, and the
 * exchange of two registers puts the second operand there.  An immediate of
 * an operand of n bits is accepted from -2^(n-1) to 2^n-1 and its low n bits
 * are written; the sign-extended 8-bit form of a wider operation accepts
 * -128 to 127 (and the same values as 16 or 32 bit patterns).  An immediate
 * that is a difference of labels, which is known only after the layout, is
 * written in the 83 /n ib form when the assembler's relaxation says it fits
 * a signed byte and in the wide form otherwise.
 *
 * A field that holds a symbol is left as zeros with a fixup.  The fixup of a
 * PC-relative field carries the distance from the field to the end of the
 * instruction (pc_bias), which the assembler adds to the addend: the
 * hardware counts the displacement from the next instruction, the
 * relocation from the field.  An immediate that names _GLOBAL_OFFSET_TABLE_
 * is the one place a field is not PC-relative and still counts from the
 * place (R_386_GOTPC): its addend is the distance from the start of the
 * instruction to the field, added to what the expression says.
 *
 * The x87 arithmetic instructions with a register destination (fsub, fsubr,
 * fdiv, fdivr with %st(i) as the destination, and their pop forms) are
 * spelled as the GNU assembler's AT&T syntax spells them, so that a text
 * assembles to the same bytes here as with GNU as: fsub %st, %st(i) is DC
 * E0+i and fsubp %st, %st(i) is DE E0+i, the opcodes the Intel manual calls
 * FSUBR; fsubr takes DC E8+i and DE E8+i, which the manual calls FSUB; fdiv
 * and fdivr swap the same way (DC F0+i and DC F8+i).  The forms with %st as
 * the destination (D8 E0+i and the like) have no such swap.
 */

#include <string.h>
#include <stdint.h>
#include <stdio.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "i386/i386.h"
#include "x86_64/x64.h"

/* The architecture's limit on the length of one instruction. */
#define I386_MAX_INSTRUCTION	15

/* The size of the buffer a mnemonic is copied into: the longest mnemonic is "cmpxchg8b". */
#define I386_MNEMONIC_SIZE	24

/* The prefix bytes the encoder writes before the opcode (SDM Vol. 2, 2.1.1 Instruction Prefixes). */
#define I386_PREFIX_LOCK		0xF0
#define I386_PREFIX_REPNE		0xF2
#define I386_PREFIX_REP			0xF3
#define I386_PREFIX_OPERAND_SIZE	0x66
#define I386_PREFIX_ADDRESS_SIZE	0x67

/* The slot of the assembler's target state that holds the mode, and its values. */
#define I386_MODE_SLOT			0
#define I386_MODE_32			0
#define I386_MODE_16			1
#define I386_MODE_16GCC			2
#define I386_MODE_64			3

/* What a failed part of an encoding reports; i386_error_message turns a code into the message. */
#define I386_ERR_MEMORY		(-1)
#define I386_ERR_DISPLACEMENT	(-2)
#define I386_ERR_MODIFIER	(-3)
#define I386_ERR_DISPLACEMENT16	(-4)
#define I386_ERR_ADDRESS16	(-5)
#define I386_ERR_IMMEDIATE	(-6)

/* The length of a jump in its short form: the opcode and the rel8 field. */
#define I386_SHORT_BRANCH_LENGTH	2

/* The name of the symbol whose address is the start of the global offset table. */
#define I386_GOT_SYMBOL		"_GLOBAL_OFFSET_TABLE_"

/*
 * What one operand position of a form accepts.
 */
enum i386_form_operand {
	I386F_NONE,
	I386F_R8, I386F_R16, I386F_R32,
	I386F_RM8, I386F_RM16, I386F_RM32,	/* register or memory of that size */
	I386F_M,	/* memory of any size (lea, push, the x87 loads and stores) */
	I386F_IMM8S16,	/* sign-extended 8-bit immediate of an operation of 16 bits: -128..127 or 0xff80..0xffff, or an expression that may end there */
	I386F_IMM8S32,	/* the same of an operation of 32 bits: -128..127 or 0xffffff80..0xffffffff */
	I386F_IMM8U,	/* 8-bit (byte operations, int, shift counts): -128..255, or an expression that must fold to one by the end of the assembly */
	I386F_IMM16,
	I386F_IMM32,	/* 32-bit or a symbol (R_386_32) */
	I386F_IMM16C,	/* a constant of 16 bits that is not a symbol and not a distance of labels (the accumulator forms) */
	I386F_IMM32C,	/* the same of 32 bits */
	I386F_ONE,	/* the constant 1 (shifts and rotates by one) */
	I386F_THREE,	/* the constant 3 (the breakpoint) */
	I386F_FARSEL,	/* the selector of a far pointer: a constant 0..65535, or an expression that must fold to one by the end of the assembly; written first */
	I386F_IMMV,	/* an immediate of the size of the operands (the offset of a far pointer) */
	I386F_MOFFS,	/* a memory operand without registers (the address of the accumulator forms of mov) */
	I386F_REL32,	/* the target of a call or a jump: rel16 or rel32 by the size of the operands */
	I386F_REL8,	/* the target of a jump that the assembler's relaxation made short: taken only when the instruction is told to be short */
	I386F_REL8F,	/* the target of a loop or of jcxz, which have no longer form: always rel8 */
	I386F_CL,	/* the %cl register */
	I386F_AL,	/* the %al register */
	I386F_AX,	/* the %ax register */
	I386F_EAX,	/* the %eax register */
	I386F_DX,	/* the port register: %dx, or (%dx) */
	I386F_SREG,	/* a segment register */
	I386F_ES, I386F_CS, I386F_SS, I386F_DS, I386F_FS, I386F_GS,	/* one segment register, in the order of the hardware numbers */
	I386F_CREG,	/* a control register */
	I386F_IRM32,	/* a register of 32 bits or memory, written with a star (indirect call and jump) */
	I386F_IR16,	/* a register of 16 bits, written with a star */
	I386F_IRM16,	/* a register of 16 bits or memory, written with a star (indirect call and jump with the size w) */
	I386F_IM,	/* memory, written with a star (far call and jump) */
	I386F_ST0,	/* %st */
	I386F_STI	/* %st(i) */
};

/* How the ModRM byte and the opcode's low bits are formed. */
#define I386_MODRM_NONE	(-1)	/* no ModRM */
#define I386_MODRM_REG	(-2)	/* reg field from the register operand */
#define I386_PLUS_R	(-3)	/* register number added to the last opcode byte */
#define I386_PLUS_I	(-4)	/* st(i) index added to the last opcode byte */
/* 0..7: the /digit opcode extension in the reg field */

/*
 * The operand size of a form.  The 0x66 prefix is written when the size
 * differs from the size of the mode.  A size that is no number of bits is
 * the size of the mode, or what it makes of it.
 */
#define I386_SZ_NONE		0	/* no operand size: 8-bit operations and instructions without one */
#define I386_SZ_MODE		1	/* the size of the mode (a jump) */
#define I386_SZ_MODE_GCC	2	/* the size of the mode, 32 bits in .code16gcc (call, ret) */
#define I386_SZ_RM_MODE_GCC	3	/* 32 bits for a register operand, otherwise as I386_SZ_MODE_GCC (indirect call and jmp) */
#define I386_SZ_16		16
#define I386_SZ_32		32

/*
 * One encodable form of one mnemonic.
 */
struct i386_form {
	const char *mnemonic;		/* full AT&T spelling with suffix */
	unsigned char operand_count;
	unsigned char operands[3];	/* enum i386_form_operand, AT&T order */
	unsigned char operand_size;	/* I386_SZ_*: the size the operand-size prefix is judged by */
	unsigned char opcode_length;
	unsigned char opcode[4];
	signed char modrm;		/* I386_MODRM_* or 0..7 */
	signed char reg_operand;	/* operand index into the reg field / +r / +i, or -1 */
	signed char rm_operand;		/* operand index into r/m, or -1 */
	signed char imm_operand;	/* operand index of the immediate or rel32, or -1 */
};

/*
 * Condition names and aliases -> tttn, for j<cc>, set<cc> and cmov<cc>l.
 */
struct i386_condition_name {
	const char *name;		/* "e", "z", "ne", "nz", ... */
	unsigned char code;
};

/*
 * What an operand of a string instruction stands for.
 */
enum i386_string_role {
	I386_STRING_SOURCE,		/* memory at (%esi) or (%si), with the override that is written, if any */
	I386_STRING_DESTINATION,	/* memory at (%edi) or (%di), which takes no override but %es */
	I386_STRING_ACCUMULATOR,	/* %al, %ax or %eax */
	I386_STRING_PORT		/* %dx */
};

/*
 * Which operands tell the size of an instruction written without a size letter.
 */
enum i386_size_rule {
	I386_SIZE_ANY,			/* any general register among the operands */
	I386_SIZE_DESTINATION,		/* the last operand: the destination of shifts and rotates */
	I386_SIZE_IN,			/* the second of two operands: the accumulator of in */
	I386_SIZE_OUT			/* the first of two operands: the accumulator of out, the source of crc32 */
};

/*
 * One instruction whose AT&T size letter may be left off when its operands tell the size.
 */
struct i386_sized_instruction {
	const char *name;
	enum i386_size_rule rule;
	char unsized_letter;		/* 'b'/'w'/'l', 'm' for mode width (w in 16-bit, l in 32-bit), or 0 when required */
};

/*
 * One string instruction: its name without the size letter and the operands that may be written with it.
 */
struct i386_string_instruction {
	const char *name;
	unsigned char roles[2];		/* enum i386_string_role, AT&T order */
};

/*
 * Register names -> (id, size), for the parser.
 */
struct i386_register_name {
	const char *name;		/* without '%' */
	cg_reg reg;
	unsigned char size;		/* 1, 2 or 4 */
	unsigned char high_byte;	/* ah, ch, dh, bh */
};

/*
 * One relocation modifier of the operand syntax: the name written after '@' and its number.
 */
struct i386_modifier_name {
	const char *name;		/* lower case; the written name is compared without regard to case */
	unsigned number;
};

static char i386_ambiguous_message[128];

static const struct i386_register_name *i386_register_lookup(const char *text, size_t length);
static int i386_condition_lookup(const char *text, unsigned *code);
static int i386_is_gpr(cg_reg reg);
static int i386_is_memory(const struct i386_asm_operand *operand);
static int i386_is_symbolic(const struct as_expr *expr);
static int i386_is_strict_constant(const struct as_expr *expr);
static const struct as_expr *i386_relax_candidate(const struct i386_asm_inst *inst);
static int i386_mnemonic_known(const char *mnemonic);
static const struct i386_sized_instruction *i386_sized_lookup(const char *mnemonic);
static char i386_size_letter(const struct i386_sized_instruction *sized, const struct i386_asm_inst *inst);
static int i386_count_jump_fits(const struct i386_form *form, unsigned address_bits);
static int i386_moves_to_code_segment(const struct i386_form *form, const struct i386_asm_inst *inst);
static int i386_is_string_form(const struct i386_form *form);
static int i386_repeat_allowed(const struct i386_form *form);
static const struct as_expr *i386_branch_candidate(const struct i386_asm_inst *inst);
static int i386_lock_allowed(const struct i386_form *form, const struct i386_asm_inst *inst);
static int i386_form_matches(const struct i386_form *form, const struct i386_asm_inst *inst);
static unsigned i386_immediate_size(unsigned form_operand);
static void i386_add_fixup(struct i386_encoded *out, unsigned offset, unsigned size, int pc_relative, uint32_t type, const struct as_expr *expr);
static int i386_displacement_type(const struct as_expr *expr, uint32_t *type);
static int i386_immediate_type(const struct as_expr *expr, unsigned form_operand, uint32_t *type);
static int i386_emit_immediate(struct i386_encoded *body, const struct i386_form *form, const struct i386_asm_inst *inst, unsigned operand_size, unsigned address_bits);
static unsigned i386_operand_size(const struct i386_form *form, const struct i386_asm_inst *inst, unsigned mode_bits);
static unsigned i386_segment_prefix(unsigned segment);
static const char *i386_error_message(int code);
static int i386_imply_string_operands(struct i386_asm_inst *inst, char *base, unsigned *segment, unsigned *address_bits, const char **message);
static const char *i386_check_string_operand(const struct i386_asm_operand *operand, unsigned role);
static const struct i386_string_instruction *i386_string_lookup(const char *mnemonic, char *letter);
static int i386_is_port(const struct i386_asm_operand *operand);
static int i386_parse_register(struct as_ctx *ctx, struct as_lexer *lex, const char *name, struct i386_asm_operand *operand);
static int i386_parse_memory(struct as_ctx *ctx, struct as_lexer *lex, struct i386_asm_operand *operand);
static int i386_parse_address_registers(struct as_ctx *ctx, struct as_lexer *lex, struct i386_asm_operand *operand);
static int i386_read_register_token(struct as_ctx *ctx, struct as_lexer *lex, const struct i386_register_name **entry);
static int i386_names_equal_folded(const char *written, const char *lower);
static int i386_name_listed(const char *name, const char *const *list);
static const char *i386_fold_word(const char *written, char *lowered, size_t size);
static unsigned i386_segment_number(const char *name);
static unsigned i386_prefix_word(const char *word, unsigned *bits);
static const struct i386_form *i386_find_form(const struct i386_asm_inst *inst, const char *mnemonic);
static const struct i386_form *i386_find_suffixed_form(const struct i386_asm_inst *inst, const char *mnemonic, char letter);
static const char *i386_ambiguous_size_message(const struct i386_asm_inst *inst, const char *base);
static int i386_operand_matches(const struct i386_asm_operand *operand, unsigned form_operand, int relax_short);
static int i386_immediate_fits(const struct as_expr *expr, unsigned form_operand, int relax_short);
static unsigned i386_register_field(const struct i386_asm_operand *operand);
static unsigned i386_hw_number(const struct i386_asm_operand *operand);
static int i386_emit_modrm(struct i386_encoded *out, unsigned reg_field, const struct i386_asm_operand *rm, unsigned default_bits);
static int i386_emit_modrm16(struct i386_encoded *out, unsigned reg_field, const struct i386_asm_operand *rm);
static void i386_put_bytes(struct i386_encoded *out, uint64_t value, unsigned size);
static int i386_resolve_mnemonic(const char *written, char *base, unsigned *condition);
static void i386_convert_got_fixup(const struct as_ctx *ctx, struct as_fixup *fixup, unsigned field_offset);
static int i386_x64_fixup(struct as_ctx *ctx, struct as_fixup *fixup);
static int i386_text_append(char *text, size_t size, size_t *used, const char *piece);
static int i386_format_operand(const struct i386_asm_inst *inst, const struct i386_asm_operand *operand, char *text, size_t size, size_t *used);
static int i386_format_number(char *text, size_t size, size_t *used, int64_t value);
static int i386_format_expression(char *text, size_t size, size_t *used, const struct as_expr *expr, int always);
static int i386_format_mnemonic(const char *mnemonic, char *name, size_t size);
static int i386_is_branch_mnemonic(const char *mnemonic);

/*
 * The forms, grouped by mnemonic and in the order they are tried: for a
 * mnemonic the form that gives the shortest encoding comes first (an imm8
 * form before the imm32 form).  The mnemonics "j<cc>", "set<cc>" and
 * "cmov<cc>l" stand for the sixteen condition codes, which are added to the
 * last opcode byte.
 */
static const struct i386_form i386_forms[] = {
	/* Values referenced: [SDM2] Vol.2 MOV instruction page, Opcode table (88, 89, 8A, 8B, 8C, 8E, A0, A1, A2, A3, B0+rb, B8+rw/rd, C6 /0, C7 /0, 0F 20, 0F 22). A move between the accumulator and a bare address takes the A0 to A3 forms, which come before the ModRM forms. */
	{ "movb", 2, { I386F_IMM8U, I386F_R8, I386F_NONE }, I386_SZ_NONE, 1, { 0xB0, 0x00 }, I386_PLUS_R, 1, -1, 0 },
	{ "movb", 2, { I386F_MOFFS, I386F_AL, I386F_NONE }, I386_SZ_NONE, 1, { 0xA0, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "movb", 2, { I386F_AL, I386F_MOFFS, I386F_NONE }, I386_SZ_NONE, 1, { 0xA2, 0x00 }, I386_MODRM_NONE, -1, -1, 1 },
	{ "movb", 2, { I386F_R8, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x88, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "movb", 2, { I386F_RM8, I386F_R8, I386F_NONE }, I386_SZ_NONE, 1, { 0x8A, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "movb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xC6, 0x00 }, 0, -1, 1, 0 },
	{ "movw", 2, { I386F_IMM16, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0xB8, 0x00 }, I386_PLUS_R, 1, -1, 0 },
	{ "movw", 2, { I386F_MOFFS, I386F_AX, I386F_NONE }, I386_SZ_16, 1, { 0xA1, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "movw", 2, { I386F_AX, I386F_MOFFS, I386F_NONE }, I386_SZ_16, 1, { 0xA3, 0x00 }, I386_MODRM_NONE, -1, -1, 1 },
	{ "movw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x89, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "movw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x8B, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "movw", 2, { I386F_IMM16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xC7, 0x00 }, 0, -1, 1, 0 },
	{ "movw", 2, { I386F_SREG, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x8C, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "movw", 2, { I386F_SREG, I386F_M, I386F_NONE }, I386_SZ_NONE, 1, { 0x8C, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "movw", 2, { I386F_RM16, I386F_SREG, I386F_NONE }, I386_SZ_NONE, 1, { 0x8E, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "movl", 2, { I386F_IMM32, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0xB8, 0x00 }, I386_PLUS_R, 1, -1, 0 },
	{ "movl", 2, { I386F_MOFFS, I386F_EAX, I386F_NONE }, I386_SZ_32, 1, { 0xA1, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "movl", 2, { I386F_EAX, I386F_MOFFS, I386F_NONE }, I386_SZ_32, 1, { 0xA3, 0x00 }, I386_MODRM_NONE, -1, -1, 1 },
	{ "movl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x89, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "movl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x8B, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "movl", 2, { I386F_IMM32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xC7, 0x00 }, 0, -1, 1, 0 },
	{ "movl", 2, { I386F_SREG, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x8C, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "movl", 2, { I386F_R32, I386F_SREG, I386F_NONE }, I386_SZ_NONE, 1, { 0x8E, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "movl", 2, { I386F_CREG, I386F_R32, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0x20 }, I386_MODRM_REG, 0, 1, -1 },
	{ "movl", 2, { I386F_R32, I386F_CREG, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0x22 }, I386_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 MOVSX/MOVSXD and MOVZX instruction pages, Opcode tables (0F BE, 0F BF, 0F B6, 0F B7). */
	{ "movsbw", 2, { I386F_RM8, I386F_R16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xBE }, I386_MODRM_REG, 1, 0, -1 },
	{ "movsbl", 2, { I386F_RM8, I386F_R32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xBE }, I386_MODRM_REG, 1, 0, -1 },
	{ "movswl", 2, { I386F_RM16, I386F_R32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xBF }, I386_MODRM_REG, 1, 0, -1 },
	{ "movzbw", 2, { I386F_RM8, I386F_R16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xB6 }, I386_MODRM_REG, 1, 0, -1 },
	{ "movzbl", 2, { I386F_RM8, I386F_R32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xB6 }, I386_MODRM_REG, 1, 0, -1 },
	{ "movzwl", 2, { I386F_RM16, I386F_R32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xB7 }, I386_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 LEA instruction page, Opcode table (8D /r), and PUSH and POP pages (50+rd, 58+rd, 6A ib, 68 iw/id, FF /6, 8F /0, 06, 0E, 16, 1E, 0F A0, 0F A8, 07, 17, 1F, 0F A1, 0F A9). The 6A form comes before the 68 form. */
	{ "leaw", 2, { I386F_M, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x8D, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "leal", 2, { I386F_M, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x8D, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "pushw", 1, { I386F_R16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x50, 0x00 }, I386_PLUS_R, 0, -1, -1 },
	{ "pushw", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xFF, 0x00 }, 6, -1, 0, -1 },
	{ "pushw", 1, { I386F_IMM8S16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x6A, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "pushw", 1, { I386F_IMM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x68, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "pushw", 1, { I386F_ES, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x06, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushw", 1, { I386F_CS, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x0E, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushw", 1, { I386F_SS, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x16, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushw", 1, { I386F_DS, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x1E, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushw", 1, { I386F_FS, I386F_NONE, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xA0 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushw", 1, { I386F_GS, I386F_NONE, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xA8 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushl", 1, { I386F_R32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x50, 0x00 }, I386_PLUS_R, 0, -1, -1 },
	{ "pushl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xFF, 0x00 }, 6, -1, 0, -1 },
	{ "pushl", 1, { I386F_IMM8S32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x6A, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "pushl", 1, { I386F_IMM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x68, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "pushl", 1, { I386F_ES, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x06, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushl", 1, { I386F_CS, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x0E, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushl", 1, { I386F_SS, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x16, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushl", 1, { I386F_DS, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x1E, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushl", 1, { I386F_FS, I386F_NONE, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xA0 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushl", 1, { I386F_GS, I386F_NONE, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xA8 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popw", 1, { I386F_R16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x58, 0x00 }, I386_PLUS_R, 0, -1, -1 },
	{ "popw", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x8F, 0x00 }, 0, -1, 0, -1 },
	{ "popw", 1, { I386F_ES, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x07, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popw", 1, { I386F_SS, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x17, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popw", 1, { I386F_DS, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x1F, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popw", 1, { I386F_FS, I386F_NONE, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xA1 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popw", 1, { I386F_GS, I386F_NONE, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xA9 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popl", 1, { I386F_R32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x58, 0x00 }, I386_PLUS_R, 0, -1, -1 },
	{ "popl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x8F, 0x00 }, 0, -1, 0, -1 },
	{ "popl", 1, { I386F_ES, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x07, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popl", 1, { I386F_SS, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x17, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popl", 1, { I386F_DS, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x1F, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popl", 1, { I386F_FS, I386F_NONE, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xA1 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popl", 1, { I386F_GS, I386F_NONE, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xA9 }, I386_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 ADD instruction page, Opcode table (80 /0 ib, 81 /0 iw/id, 83 /0 ib, 00, 01, 02, 03, 04, 05). A constant that fits a signed byte takes the 83 form, otherwise one for the accumulator takes its short form before the 81 form. */
	{ "addb", 2, { I386F_IMM8U, I386F_AL, I386F_NONE }, I386_SZ_NONE, 1, { 0x04, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "addb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x80, 0x00 }, 0, -1, 1, 0 },
	{ "addb", 2, { I386F_R8, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x00, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "addb", 2, { I386F_RM8, I386F_R8, I386F_NONE }, I386_SZ_NONE, 1, { 0x02, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "addw", 2, { I386F_IMM8S16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x83, 0x00 }, 0, -1, 1, 0 },
	{ "addw", 2, { I386F_IMM16C, I386F_AX, I386F_NONE }, I386_SZ_16, 1, { 0x05, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "addw", 2, { I386F_IMM16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x81, 0x00 }, 0, -1, 1, 0 },
	{ "addw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x01, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "addw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x03, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "addl", 2, { I386F_IMM8S32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x83, 0x00 }, 0, -1, 1, 0 },
	{ "addl", 2, { I386F_IMM32C, I386F_EAX, I386F_NONE }, I386_SZ_32, 1, { 0x05, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "addl", 2, { I386F_IMM32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x81, 0x00 }, 0, -1, 1, 0 },
	{ "addl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x01, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "addl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x03, 0x00 }, I386_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 OR instruction page, Opcode table (80 /1 ib, 81 /1 iw/id, 83 /1 ib, 08, 09, 0A, 0B, 0C, 0D). A constant that fits a signed byte takes the 83 form, otherwise one for the accumulator takes its short form before the 81 form. */
	{ "orb", 2, { I386F_IMM8U, I386F_AL, I386F_NONE }, I386_SZ_NONE, 1, { 0x0C, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "orb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x80, 0x00 }, 1, -1, 1, 0 },
	{ "orb", 2, { I386F_R8, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x08, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "orb", 2, { I386F_RM8, I386F_R8, I386F_NONE }, I386_SZ_NONE, 1, { 0x0A, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "orw", 2, { I386F_IMM8S16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x83, 0x00 }, 1, -1, 1, 0 },
	{ "orw", 2, { I386F_IMM16C, I386F_AX, I386F_NONE }, I386_SZ_16, 1, { 0x0D, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "orw", 2, { I386F_IMM16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x81, 0x00 }, 1, -1, 1, 0 },
	{ "orw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x09, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "orw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x0B, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "orl", 2, { I386F_IMM8S32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x83, 0x00 }, 1, -1, 1, 0 },
	{ "orl", 2, { I386F_IMM32C, I386F_EAX, I386F_NONE }, I386_SZ_32, 1, { 0x0D, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "orl", 2, { I386F_IMM32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x81, 0x00 }, 1, -1, 1, 0 },
	{ "orl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x09, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "orl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x0B, 0x00 }, I386_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 ADC instruction page, Opcode table (80 /2 ib, 81 /2 iw/id, 83 /2 ib, 10, 11, 12, 13, 14, 15). A constant that fits a signed byte takes the 83 form, otherwise one for the accumulator takes its short form before the 81 form. */
	{ "adcb", 2, { I386F_IMM8U, I386F_AL, I386F_NONE }, I386_SZ_NONE, 1, { 0x14, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "adcb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x80, 0x00 }, 2, -1, 1, 0 },
	{ "adcb", 2, { I386F_R8, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x10, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "adcb", 2, { I386F_RM8, I386F_R8, I386F_NONE }, I386_SZ_NONE, 1, { 0x12, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "adcw", 2, { I386F_IMM8S16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x83, 0x00 }, 2, -1, 1, 0 },
	{ "adcw", 2, { I386F_IMM16C, I386F_AX, I386F_NONE }, I386_SZ_16, 1, { 0x15, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "adcw", 2, { I386F_IMM16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x81, 0x00 }, 2, -1, 1, 0 },
	{ "adcw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x11, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "adcw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x13, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "adcl", 2, { I386F_IMM8S32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x83, 0x00 }, 2, -1, 1, 0 },
	{ "adcl", 2, { I386F_IMM32C, I386F_EAX, I386F_NONE }, I386_SZ_32, 1, { 0x15, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "adcl", 2, { I386F_IMM32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x81, 0x00 }, 2, -1, 1, 0 },
	{ "adcl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x11, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "adcl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x13, 0x00 }, I386_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 SBB instruction page, Opcode table (80 /3 ib, 81 /3 iw/id, 83 /3 ib, 18, 19, 1A, 1B, 1C, 1D). A constant that fits a signed byte takes the 83 form, otherwise one for the accumulator takes its short form before the 81 form. */
	{ "sbbb", 2, { I386F_IMM8U, I386F_AL, I386F_NONE }, I386_SZ_NONE, 1, { 0x1C, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "sbbb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x80, 0x00 }, 3, -1, 1, 0 },
	{ "sbbb", 2, { I386F_R8, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x18, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "sbbb", 2, { I386F_RM8, I386F_R8, I386F_NONE }, I386_SZ_NONE, 1, { 0x1A, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "sbbw", 2, { I386F_IMM8S16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x83, 0x00 }, 3, -1, 1, 0 },
	{ "sbbw", 2, { I386F_IMM16C, I386F_AX, I386F_NONE }, I386_SZ_16, 1, { 0x1D, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "sbbw", 2, { I386F_IMM16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x81, 0x00 }, 3, -1, 1, 0 },
	{ "sbbw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x19, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "sbbw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x1B, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "sbbl", 2, { I386F_IMM8S32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x83, 0x00 }, 3, -1, 1, 0 },
	{ "sbbl", 2, { I386F_IMM32C, I386F_EAX, I386F_NONE }, I386_SZ_32, 1, { 0x1D, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "sbbl", 2, { I386F_IMM32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x81, 0x00 }, 3, -1, 1, 0 },
	{ "sbbl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x19, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "sbbl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x1B, 0x00 }, I386_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 AND instruction page, Opcode table (80 /4 ib, 81 /4 iw/id, 83 /4 ib, 20, 21, 22, 23, 24, 25). A constant that fits a signed byte takes the 83 form, otherwise one for the accumulator takes its short form before the 81 form. */
	{ "andb", 2, { I386F_IMM8U, I386F_AL, I386F_NONE }, I386_SZ_NONE, 1, { 0x24, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "andb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x80, 0x00 }, 4, -1, 1, 0 },
	{ "andb", 2, { I386F_R8, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x20, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "andb", 2, { I386F_RM8, I386F_R8, I386F_NONE }, I386_SZ_NONE, 1, { 0x22, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "andw", 2, { I386F_IMM8S16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x83, 0x00 }, 4, -1, 1, 0 },
	{ "andw", 2, { I386F_IMM16C, I386F_AX, I386F_NONE }, I386_SZ_16, 1, { 0x25, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "andw", 2, { I386F_IMM16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x81, 0x00 }, 4, -1, 1, 0 },
	{ "andw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x21, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "andw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x23, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "andl", 2, { I386F_IMM8S32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x83, 0x00 }, 4, -1, 1, 0 },
	{ "andl", 2, { I386F_IMM32C, I386F_EAX, I386F_NONE }, I386_SZ_32, 1, { 0x25, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "andl", 2, { I386F_IMM32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x81, 0x00 }, 4, -1, 1, 0 },
	{ "andl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x21, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "andl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x23, 0x00 }, I386_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 SUB instruction page, Opcode table (80 /5 ib, 81 /5 iw/id, 83 /5 ib, 28, 29, 2A, 2B, 2C, 2D). A constant that fits a signed byte takes the 83 form, otherwise one for the accumulator takes its short form before the 81 form. */
	{ "subb", 2, { I386F_IMM8U, I386F_AL, I386F_NONE }, I386_SZ_NONE, 1, { 0x2C, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "subb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x80, 0x00 }, 5, -1, 1, 0 },
	{ "subb", 2, { I386F_R8, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x28, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "subb", 2, { I386F_RM8, I386F_R8, I386F_NONE }, I386_SZ_NONE, 1, { 0x2A, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "subw", 2, { I386F_IMM8S16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x83, 0x00 }, 5, -1, 1, 0 },
	{ "subw", 2, { I386F_IMM16C, I386F_AX, I386F_NONE }, I386_SZ_16, 1, { 0x2D, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "subw", 2, { I386F_IMM16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x81, 0x00 }, 5, -1, 1, 0 },
	{ "subw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x29, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "subw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x2B, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "subl", 2, { I386F_IMM8S32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x83, 0x00 }, 5, -1, 1, 0 },
	{ "subl", 2, { I386F_IMM32C, I386F_EAX, I386F_NONE }, I386_SZ_32, 1, { 0x2D, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "subl", 2, { I386F_IMM32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x81, 0x00 }, 5, -1, 1, 0 },
	{ "subl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x29, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "subl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x2B, 0x00 }, I386_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 XOR instruction page, Opcode table (80 /6 ib, 81 /6 iw/id, 83 /6 ib, 30, 31, 32, 33, 34, 35). A constant that fits a signed byte takes the 83 form, otherwise one for the accumulator takes its short form before the 81 form. */
	{ "xorb", 2, { I386F_IMM8U, I386F_AL, I386F_NONE }, I386_SZ_NONE, 1, { 0x34, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "xorb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x80, 0x00 }, 6, -1, 1, 0 },
	{ "xorb", 2, { I386F_R8, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x30, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "xorb", 2, { I386F_RM8, I386F_R8, I386F_NONE }, I386_SZ_NONE, 1, { 0x32, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "xorw", 2, { I386F_IMM8S16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x83, 0x00 }, 6, -1, 1, 0 },
	{ "xorw", 2, { I386F_IMM16C, I386F_AX, I386F_NONE }, I386_SZ_16, 1, { 0x35, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "xorw", 2, { I386F_IMM16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x81, 0x00 }, 6, -1, 1, 0 },
	{ "xorw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x31, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "xorw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x33, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "xorl", 2, { I386F_IMM8S32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x83, 0x00 }, 6, -1, 1, 0 },
	{ "xorl", 2, { I386F_IMM32C, I386F_EAX, I386F_NONE }, I386_SZ_32, 1, { 0x35, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "xorl", 2, { I386F_IMM32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x81, 0x00 }, 6, -1, 1, 0 },
	{ "xorl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x31, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "xorl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x33, 0x00 }, I386_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 CMP instruction page, Opcode table (80 /7 ib, 81 /7 iw/id, 83 /7 ib, 38, 39, 3A, 3B, 3C, 3D). A constant that fits a signed byte takes the 83 form, otherwise one for the accumulator takes its short form before the 81 form. */
	{ "cmpb", 2, { I386F_IMM8U, I386F_AL, I386F_NONE }, I386_SZ_NONE, 1, { 0x3C, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "cmpb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x80, 0x00 }, 7, -1, 1, 0 },
	{ "cmpb", 2, { I386F_R8, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x38, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "cmpb", 2, { I386F_RM8, I386F_R8, I386F_NONE }, I386_SZ_NONE, 1, { 0x3A, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "cmpw", 2, { I386F_IMM8S16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x83, 0x00 }, 7, -1, 1, 0 },
	{ "cmpw", 2, { I386F_IMM16C, I386F_AX, I386F_NONE }, I386_SZ_16, 1, { 0x3D, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "cmpw", 2, { I386F_IMM16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x81, 0x00 }, 7, -1, 1, 0 },
	{ "cmpw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x39, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "cmpw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x3B, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "cmpl", 2, { I386F_IMM8S32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x83, 0x00 }, 7, -1, 1, 0 },
	{ "cmpl", 2, { I386F_IMM32C, I386F_EAX, I386F_NONE }, I386_SZ_32, 1, { 0x3D, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "cmpl", 2, { I386F_IMM32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x81, 0x00 }, 7, -1, 1, 0 },
	{ "cmpl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x39, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "cmpl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x3B, 0x00 }, I386_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 TEST instruction page, Opcode table (A8 ib, A9 iw/id, F6 /0 ib, F7 /0 iw/id, 84 /r, 85 /r). There is no short immediate form, so the accumulator form is written for any immediate. */
	{ "testb", 2, { I386F_IMM8U, I386F_AL, I386F_NONE }, I386_SZ_NONE, 1, { 0xA8, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "testb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xF6, 0x00 }, 0, -1, 1, 0 },
	{ "testb", 2, { I386F_R8, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x84, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "testw", 2, { I386F_IMM16, I386F_AX, I386F_NONE }, I386_SZ_16, 1, { 0xA9, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "testw", 2, { I386F_IMM16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xF7, 0x00 }, 0, -1, 1, 0 },
	{ "testw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x85, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "testl", 2, { I386F_IMM32, I386F_EAX, I386F_NONE }, I386_SZ_32, 1, { 0xA9, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "testl", 2, { I386F_IMM32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xF7, 0x00 }, 0, -1, 1, 0 },
	{ "testl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x85, 0x00 }, I386_MODRM_REG, 0, 1, -1 },

	/* Values referenced: [SDM2] Vol.2 XCHG instruction page, Opcode table (90+rw/rd, 86 /r, 87 /r). An exchange with the accumulator is the one-byte form; a register pair has the second operand in the reg field. */
	{ "xchgw", 2, { I386F_AX, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x90, 0x00 }, I386_PLUS_R, 1, -1, -1 },
	{ "xchgw", 2, { I386F_R16, I386F_AX, I386F_NONE }, I386_SZ_16, 1, { 0x90, 0x00 }, I386_PLUS_R, 0, -1, -1 },
	{ "xchgl", 2, { I386F_EAX, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x90, 0x00 }, I386_PLUS_R, 1, -1, -1 },
	{ "xchgl", 2, { I386F_R32, I386F_EAX, I386F_NONE }, I386_SZ_32, 1, { 0x90, 0x00 }, I386_PLUS_R, 0, -1, -1 },
	{ "xchgb", 2, { I386F_RM8, I386F_R8, I386F_NONE }, I386_SZ_NONE, 1, { 0x86, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "xchgb", 2, { I386F_R8, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0x86, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "xchgw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x87, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "xchgw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0x87, 0x00 }, I386_MODRM_REG, 0, 1, -1 },
	{ "xchgl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x87, 0x00 }, I386_MODRM_REG, 1, 0, -1 },
	{ "xchgl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0x87, 0x00 }, I386_MODRM_REG, 0, 1, -1 },

	/* Values referenced: [SDM2] Vol.2 INC and DEC instruction pages, Opcode tables (FE /0, FF /0, 40+rw/rd, FE /1, FF /1, 48+rw/rd). A register of 16 or 32 bits takes the one-byte form. */
	{ "incb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xFE, 0x00 }, 0, -1, 0, -1 },
	{ "incw", 1, { I386F_R16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x40, 0x00 }, I386_PLUS_R, 0, -1, -1 },
	{ "incw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xFF, 0x00 }, 0, -1, 0, -1 },
	{ "incl", 1, { I386F_R32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x40, 0x00 }, I386_PLUS_R, 0, -1, -1 },
	{ "incl", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xFF, 0x00 }, 0, -1, 0, -1 },
	{ "decb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xFE, 0x00 }, 1, -1, 0, -1 },
	{ "decw", 1, { I386F_R16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x48, 0x00 }, I386_PLUS_R, 0, -1, -1 },
	{ "decw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xFF, 0x00 }, 1, -1, 0, -1 },
	{ "decl", 1, { I386F_R32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x48, 0x00 }, I386_PLUS_R, 0, -1, -1 },
	{ "decl", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xFF, 0x00 }, 1, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 NOT, NEG, MUL, IMUL, DIV and IDIV instruction pages, Opcode tables (F6 /n, F7 /n; 0F AF /r, 6B /r ib, 69 /r iw/id). */
	{ "notb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xF6, 0x00 }, 2, -1, 0, -1 },
	{ "notw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xF7, 0x00 }, 2, -1, 0, -1 },
	{ "notl", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xF7, 0x00 }, 2, -1, 0, -1 },
	{ "negb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xF6, 0x00 }, 3, -1, 0, -1 },
	{ "negw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xF7, 0x00 }, 3, -1, 0, -1 },
	{ "negl", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xF7, 0x00 }, 3, -1, 0, -1 },
	{ "mulb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xF6, 0x00 }, 4, -1, 0, -1 },
	{ "mulw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xF7, 0x00 }, 4, -1, 0, -1 },
	{ "mull", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xF7, 0x00 }, 4, -1, 0, -1 },
	{ "imulb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xF6, 0x00 }, 5, -1, 0, -1 },
	{ "imulw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xF7, 0x00 }, 5, -1, 0, -1 },
	{ "imull", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xF7, 0x00 }, 5, -1, 0, -1 },
	{ "divb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xF6, 0x00 }, 6, -1, 0, -1 },
	{ "divw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xF7, 0x00 }, 6, -1, 0, -1 },
	{ "divl", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xF7, 0x00 }, 6, -1, 0, -1 },
	{ "idivb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xF6, 0x00 }, 7, -1, 0, -1 },
	{ "idivw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xF7, 0x00 }, 7, -1, 0, -1 },
	{ "idivl", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xF7, 0x00 }, 7, -1, 0, -1 },
	{ "imulw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xAF }, I386_MODRM_REG, 1, 0, -1 },
	{ "imulw", 3, { I386F_IMM8S16, I386F_RM16, I386F_R16 }, I386_SZ_16, 1, { 0x6B, 0x00 }, I386_MODRM_REG, 2, 1, 0 },
	{ "imulw", 3, { I386F_IMM16, I386F_RM16, I386F_R16 }, I386_SZ_16, 1, { 0x69, 0x00 }, I386_MODRM_REG, 2, 1, 0 },
	{ "imulw", 2, { I386F_IMM8S16, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x6B, 0x00 }, I386_MODRM_REG, 1, 1, 0 },
	{ "imulw", 2, { I386F_IMM16, I386F_R16, I386F_NONE }, I386_SZ_16, 1, { 0x69, 0x00 }, I386_MODRM_REG, 1, 1, 0 },
	{ "imull", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xAF }, I386_MODRM_REG, 1, 0, -1 },
	{ "imull", 3, { I386F_IMM8S32, I386F_RM32, I386F_R32 }, I386_SZ_32, 1, { 0x6B, 0x00 }, I386_MODRM_REG, 2, 1, 0 },
	{ "imull", 3, { I386F_IMM32, I386F_RM32, I386F_R32 }, I386_SZ_32, 1, { 0x69, 0x00 }, I386_MODRM_REG, 2, 1, 0 },
	{ "imull", 2, { I386F_IMM8S32, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x6B, 0x00 }, I386_MODRM_REG, 1, 1, 0 },
	{ "imull", 2, { I386F_IMM32, I386F_R32, I386F_NONE }, I386_SZ_32, 1, { 0x69, 0x00 }, I386_MODRM_REG, 1, 1, 0 },

	/* Values referenced: [SDM2] Vol.2 CBW/CWDE, CWD/CDQ, LAHF, SAHF, LEAVE, NOP, RET, IRET, INT, UD, HLT, CLI, STI, CLD, STD, CLC, STC, CMC, CPUID, RDMSR, WRMSR, RDTSC, WBINVD and INVD pages (98, 99, 9F, 9E, C9, 90, C3, C2 iw, CB, CA iw, CF, CC, CD ib, 0F 0B, F4, FA, FB, FC, FD, F8, F9, F5, 0F A2, 0F 32, 0F 30, 0F 31, 0F 09, 0F 08, 9C, 9D, 60, 61). */
	{ "cbtw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x98, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "cwtl", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x98, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "cwtd", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x99, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "cltd", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x99, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "lahf", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0x9F, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "sahf", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0x9E, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "leave", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xC9, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "nop", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0x90, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pause", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xF3, 0x90 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "ret", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0xC3, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "ret", 1, { I386F_IMM16, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0xC2, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "retw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xC3, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "retw", 1, { I386F_IMM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xC2, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "retl", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xC3, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "retl", 1, { I386F_IMM16, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xC2, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "lret", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0xCB, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "lret", 1, { I386F_IMM16, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0xCA, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "lretw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xCB, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "lretw", 1, { I386F_IMM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xCA, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "lretl", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xCB, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "lretl", 1, { I386F_IMM16, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xCA, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "iret", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0xCF, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "iretw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xCF, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "iretl", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xCF, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushf", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0x9C, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushfw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x9C, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushfl", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x9C, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popf", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0x9D, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popfw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x9D, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popfl", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x9D, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pusha", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0x60, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushaw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x60, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "pushal", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x60, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popa", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0x61, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popaw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x61, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "popal", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x61, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "int", 1, { I386F_THREE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xCC, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "int", 1, { I386F_IMM8U, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xCD, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "int3", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xCC, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "ud2", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0x0B }, I386_MODRM_NONE, -1, -1, -1 },
	{ "hlt", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xF4, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "cli", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xFA, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "sti", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xFB, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "cld", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xFC, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "std", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xFD, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "clc", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xF8, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "stc", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xF9, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "cmc", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xF5, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "cpuid", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0xA2 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "rdmsr", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0x32 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "wrmsr", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0x30 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "rdtsc", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0x31 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "wbinvd", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0x09 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "invd", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0x08 }, I386_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 MOVS, CMPS, SCAS, LODS, STOS, INS and OUTS instruction pages, Opcode tables (A4, A5, A6, A7, AA, AB, AC, AD, AE, AF, 6C, 6D, 6E, 6F). The operands of a string instruction are implied. */
	{ "movsb", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xA4, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "movsw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xA5, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "movsl", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xA5, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "cmpsb", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xA6, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "cmpsw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xA7, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "cmpsl", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xA7, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "stosb", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xAA, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "stosw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xAB, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "stosl", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xAB, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "lodsb", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xAC, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "lodsw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xAD, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "lodsl", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xAD, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "scasb", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xAE, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "scasw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xAF, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "scasl", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xAF, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "insb", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0x6C, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "insw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x6D, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "insl", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x6D, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "outsb", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0x6E, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "outsw", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0x6F, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "outsl", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0x6F, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 IN and OUT instruction pages, Opcode tables (E4 ib, E5 ib, EC, ED, E6 ib, E7 ib, EE, EF). */
	{ "inb", 2, { I386F_IMM8U, I386F_AL, I386F_NONE }, I386_SZ_NONE, 1, { 0xE4, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "inb", 2, { I386F_DX, I386F_AL, I386F_NONE }, I386_SZ_NONE, 1, { 0xEC, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "inw", 2, { I386F_IMM8U, I386F_AX, I386F_NONE }, I386_SZ_16, 1, { 0xE5, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "inw", 2, { I386F_DX, I386F_AX, I386F_NONE }, I386_SZ_16, 1, { 0xED, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "inl", 2, { I386F_IMM8U, I386F_EAX, I386F_NONE }, I386_SZ_32, 1, { 0xE5, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "inl", 2, { I386F_DX, I386F_EAX, I386F_NONE }, I386_SZ_32, 1, { 0xED, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "outb", 2, { I386F_AL, I386F_IMM8U, I386F_NONE }, I386_SZ_NONE, 1, { 0xE6, 0x00 }, I386_MODRM_NONE, -1, -1, 1 },
	{ "outb", 2, { I386F_AL, I386F_DX, I386F_NONE }, I386_SZ_NONE, 1, { 0xEE, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "outw", 2, { I386F_AX, I386F_IMM8U, I386F_NONE }, I386_SZ_16, 1, { 0xE7, 0x00 }, I386_MODRM_NONE, -1, -1, 1 },
	{ "outw", 2, { I386F_AX, I386F_DX, I386F_NONE }, I386_SZ_16, 1, { 0xEF, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "outl", 2, { I386F_EAX, I386F_IMM8U, I386F_NONE }, I386_SZ_32, 1, { 0xE7, 0x00 }, I386_MODRM_NONE, -1, -1, 1 },
	{ "outl", 2, { I386F_EAX, I386F_DX, I386F_NONE }, I386_SZ_32, 1, { 0xEF, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },

	/* The same with the accumulator left out: the size letter tells which it is. */
	{ "inb", 1, { I386F_IMM8U, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xE4, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "inb", 1, { I386F_DX, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xEC, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "inw", 1, { I386F_IMM8U, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xE5, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "inw", 1, { I386F_DX, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xED, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "inl", 1, { I386F_IMM8U, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xE5, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "inl", 1, { I386F_DX, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xED, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "outb", 1, { I386F_IMM8U, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xE6, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "outb", 1, { I386F_DX, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xEE, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "outw", 1, { I386F_IMM8U, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xE7, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "outw", 1, { I386F_DX, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xEF, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "outl", 1, { I386F_IMM8U, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xE7, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "outl", 1, { I386F_DX, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xEF, 0x00 }, I386_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 POPCNT, TZCNT and LZCNT instruction pages, Opcode tables (F3 0F B8 /r, F3 0F BC /r and F3 0F BD /r; the F3 is part of the opcode and follows 66). */
	{ "popcntw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 3, { 0xF3, 0x0F, 0xB8 }, I386_MODRM_REG, 1, 0, -1 },
	{ "popcntl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 3, { 0xF3, 0x0F, 0xB8 }, I386_MODRM_REG, 1, 0, -1 },
	{ "tzcntw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 3, { 0xF3, 0x0F, 0xBC }, I386_MODRM_REG, 1, 0, -1 },
	{ "tzcntl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 3, { 0xF3, 0x0F, 0xBC }, I386_MODRM_REG, 1, 0, -1 },
	{ "lzcntw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 3, { 0xF3, 0x0F, 0xBD }, I386_MODRM_REG, 1, 0, -1 },
	{ "lzcntl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 3, { 0xF3, 0x0F, 0xBD }, I386_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 RCL/RCR/ROL/ROR, SAL/SAR/SHL/SHR and SHLD, SHRD instruction pages, Opcode tables (D0 /n, D1 /n, C0 /n ib, C1 /n ib, D2 /n, D3 /n; 0F A4 /r ib, 0F AC /r ib). A shift by the constant 1 and a shift with no count take the D0 and D1 forms. */
	{ "rolb", 2, { I386F_ONE, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 0, -1, 1, -1 },
	{ "rolb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xC0, 0x00 }, 0, -1, 1, 0 },
	{ "rolb", 2, { I386F_CL, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD2, 0x00 }, 0, -1, 1, -1 },
	{ "rolb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 0, -1, 0, -1 },
	{ "rolw", 2, { I386F_ONE, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 0, -1, 1, -1 },
	{ "rolw", 2, { I386F_IMM8U, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xC1, 0x00 }, 0, -1, 1, 0 },
	{ "rolw", 2, { I386F_CL, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD3, 0x00 }, 0, -1, 1, -1 },
	{ "rolw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 0, -1, 0, -1 },
	{ "roll", 2, { I386F_ONE, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 0, -1, 1, -1 },
	{ "roll", 2, { I386F_IMM8U, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xC1, 0x00 }, 0, -1, 1, 0 },
	{ "roll", 2, { I386F_CL, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD3, 0x00 }, 0, -1, 1, -1 },
	{ "roll", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 0, -1, 0, -1 },
	{ "rorb", 2, { I386F_ONE, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 1, -1, 1, -1 },
	{ "rorb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xC0, 0x00 }, 1, -1, 1, 0 },
	{ "rorb", 2, { I386F_CL, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD2, 0x00 }, 1, -1, 1, -1 },
	{ "rorb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 1, -1, 0, -1 },
	{ "rorw", 2, { I386F_ONE, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 1, -1, 1, -1 },
	{ "rorw", 2, { I386F_IMM8U, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xC1, 0x00 }, 1, -1, 1, 0 },
	{ "rorw", 2, { I386F_CL, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD3, 0x00 }, 1, -1, 1, -1 },
	{ "rorw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 1, -1, 0, -1 },
	{ "rorl", 2, { I386F_ONE, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 1, -1, 1, -1 },
	{ "rorl", 2, { I386F_IMM8U, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xC1, 0x00 }, 1, -1, 1, 0 },
	{ "rorl", 2, { I386F_CL, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD3, 0x00 }, 1, -1, 1, -1 },
	{ "rorl", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 1, -1, 0, -1 },
	{ "rclb", 2, { I386F_ONE, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 2, -1, 1, -1 },
	{ "rclb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xC0, 0x00 }, 2, -1, 1, 0 },
	{ "rclb", 2, { I386F_CL, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD2, 0x00 }, 2, -1, 1, -1 },
	{ "rclb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 2, -1, 0, -1 },
	{ "rclw", 2, { I386F_ONE, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 2, -1, 1, -1 },
	{ "rclw", 2, { I386F_IMM8U, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xC1, 0x00 }, 2, -1, 1, 0 },
	{ "rclw", 2, { I386F_CL, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD3, 0x00 }, 2, -1, 1, -1 },
	{ "rclw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 2, -1, 0, -1 },
	{ "rcll", 2, { I386F_ONE, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 2, -1, 1, -1 },
	{ "rcll", 2, { I386F_IMM8U, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xC1, 0x00 }, 2, -1, 1, 0 },
	{ "rcll", 2, { I386F_CL, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD3, 0x00 }, 2, -1, 1, -1 },
	{ "rcll", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 2, -1, 0, -1 },
	{ "rcrb", 2, { I386F_ONE, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 3, -1, 1, -1 },
	{ "rcrb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xC0, 0x00 }, 3, -1, 1, 0 },
	{ "rcrb", 2, { I386F_CL, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD2, 0x00 }, 3, -1, 1, -1 },
	{ "rcrb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 3, -1, 0, -1 },
	{ "rcrw", 2, { I386F_ONE, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 3, -1, 1, -1 },
	{ "rcrw", 2, { I386F_IMM8U, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xC1, 0x00 }, 3, -1, 1, 0 },
	{ "rcrw", 2, { I386F_CL, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD3, 0x00 }, 3, -1, 1, -1 },
	{ "rcrw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 3, -1, 0, -1 },
	{ "rcrl", 2, { I386F_ONE, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 3, -1, 1, -1 },
	{ "rcrl", 2, { I386F_IMM8U, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xC1, 0x00 }, 3, -1, 1, 0 },
	{ "rcrl", 2, { I386F_CL, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD3, 0x00 }, 3, -1, 1, -1 },
	{ "rcrl", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 3, -1, 0, -1 },
	{ "shlb", 2, { I386F_ONE, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 4, -1, 1, -1 },
	{ "shlb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xC0, 0x00 }, 4, -1, 1, 0 },
	{ "shlb", 2, { I386F_CL, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD2, 0x00 }, 4, -1, 1, -1 },
	{ "shlb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 4, -1, 0, -1 },
	{ "shlw", 2, { I386F_ONE, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 4, -1, 1, -1 },
	{ "shlw", 2, { I386F_IMM8U, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xC1, 0x00 }, 4, -1, 1, 0 },
	{ "shlw", 2, { I386F_CL, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD3, 0x00 }, 4, -1, 1, -1 },
	{ "shlw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 4, -1, 0, -1 },
	{ "shll", 2, { I386F_ONE, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 4, -1, 1, -1 },
	{ "shll", 2, { I386F_IMM8U, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xC1, 0x00 }, 4, -1, 1, 0 },
	{ "shll", 2, { I386F_CL, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD3, 0x00 }, 4, -1, 1, -1 },
	{ "shll", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 4, -1, 0, -1 },
	{ "salb", 2, { I386F_ONE, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 4, -1, 1, -1 },
	{ "salb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xC0, 0x00 }, 4, -1, 1, 0 },
	{ "salb", 2, { I386F_CL, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD2, 0x00 }, 4, -1, 1, -1 },
	{ "salb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 4, -1, 0, -1 },
	{ "salw", 2, { I386F_ONE, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 4, -1, 1, -1 },
	{ "salw", 2, { I386F_IMM8U, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xC1, 0x00 }, 4, -1, 1, 0 },
	{ "salw", 2, { I386F_CL, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD3, 0x00 }, 4, -1, 1, -1 },
	{ "salw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 4, -1, 0, -1 },
	{ "sall", 2, { I386F_ONE, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 4, -1, 1, -1 },
	{ "sall", 2, { I386F_IMM8U, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xC1, 0x00 }, 4, -1, 1, 0 },
	{ "sall", 2, { I386F_CL, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD3, 0x00 }, 4, -1, 1, -1 },
	{ "sall", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 4, -1, 0, -1 },
	{ "shrb", 2, { I386F_ONE, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 5, -1, 1, -1 },
	{ "shrb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xC0, 0x00 }, 5, -1, 1, 0 },
	{ "shrb", 2, { I386F_CL, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD2, 0x00 }, 5, -1, 1, -1 },
	{ "shrb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 5, -1, 0, -1 },
	{ "shrw", 2, { I386F_ONE, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 5, -1, 1, -1 },
	{ "shrw", 2, { I386F_IMM8U, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xC1, 0x00 }, 5, -1, 1, 0 },
	{ "shrw", 2, { I386F_CL, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD3, 0x00 }, 5, -1, 1, -1 },
	{ "shrw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 5, -1, 0, -1 },
	{ "shrl", 2, { I386F_ONE, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 5, -1, 1, -1 },
	{ "shrl", 2, { I386F_IMM8U, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xC1, 0x00 }, 5, -1, 1, 0 },
	{ "shrl", 2, { I386F_CL, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD3, 0x00 }, 5, -1, 1, -1 },
	{ "shrl", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 5, -1, 0, -1 },
	{ "sarb", 2, { I386F_ONE, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 7, -1, 1, -1 },
	{ "sarb", 2, { I386F_IMM8U, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xC0, 0x00 }, 7, -1, 1, 0 },
	{ "sarb", 2, { I386F_CL, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 1, { 0xD2, 0x00 }, 7, -1, 1, -1 },
	{ "sarb", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD0, 0x00 }, 7, -1, 0, -1 },
	{ "sarw", 2, { I386F_ONE, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 7, -1, 1, -1 },
	{ "sarw", 2, { I386F_IMM8U, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xC1, 0x00 }, 7, -1, 1, 0 },
	{ "sarw", 2, { I386F_CL, I386F_RM16, I386F_NONE }, I386_SZ_16, 1, { 0xD3, 0x00 }, 7, -1, 1, -1 },
	{ "sarw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xD1, 0x00 }, 7, -1, 0, -1 },
	{ "sarl", 2, { I386F_ONE, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 7, -1, 1, -1 },
	{ "sarl", 2, { I386F_IMM8U, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xC1, 0x00 }, 7, -1, 1, 0 },
	{ "sarl", 2, { I386F_CL, I386F_RM32, I386F_NONE }, I386_SZ_32, 1, { 0xD3, 0x00 }, 7, -1, 1, -1 },
	{ "sarl", 1, { I386F_RM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xD1, 0x00 }, 7, -1, 0, -1 },
	{ "shldw", 3, { I386F_IMM8U, I386F_R16, I386F_RM16 }, I386_SZ_16, 2, { 0x0F, 0xA4 }, I386_MODRM_REG, 1, 2, 0 },
	{ "shldw", 3, { I386F_CL, I386F_R16, I386F_RM16 }, I386_SZ_16, 2, { 0x0F, 0xA5 }, I386_MODRM_REG, 1, 2, -1 },
	{ "shldw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xA5 }, I386_MODRM_REG, 0, 1, -1 },
	{ "shldl", 3, { I386F_IMM8U, I386F_R32, I386F_RM32 }, I386_SZ_32, 2, { 0x0F, 0xA4 }, I386_MODRM_REG, 1, 2, 0 },
	{ "shldl", 3, { I386F_CL, I386F_R32, I386F_RM32 }, I386_SZ_32, 2, { 0x0F, 0xA5 }, I386_MODRM_REG, 1, 2, -1 },
	{ "shldl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xA5 }, I386_MODRM_REG, 0, 1, -1 },
	{ "shrdw", 3, { I386F_IMM8U, I386F_R16, I386F_RM16 }, I386_SZ_16, 2, { 0x0F, 0xAC }, I386_MODRM_REG, 1, 2, 0 },
	{ "shrdw", 3, { I386F_CL, I386F_R16, I386F_RM16 }, I386_SZ_16, 2, { 0x0F, 0xAD }, I386_MODRM_REG, 1, 2, -1 },
	{ "shrdw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xAD }, I386_MODRM_REG, 0, 1, -1 },
	{ "shrdl", 3, { I386F_IMM8U, I386F_R32, I386F_RM32 }, I386_SZ_32, 2, { 0x0F, 0xAC }, I386_MODRM_REG, 1, 2, 0 },
	{ "shrdl", 3, { I386F_CL, I386F_R32, I386F_RM32 }, I386_SZ_32, 2, { 0x0F, 0xAD }, I386_MODRM_REG, 1, 2, -1 },
	{ "shrdl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xAD }, I386_MODRM_REG, 0, 1, -1 },

	/* Values referenced: [SDM2] Vol.2 BT, BTC, BTR and BTS instruction pages, Opcode tables (0F A3, 0F AB, 0F B3, 0F BB, 0F BA /4 to /7 ib). */
	{ "btw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xA3 }, I386_MODRM_REG, 0, 1, -1 },
	{ "btw", 2, { I386F_IMM8U, I386F_RM16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xBA }, 4, -1, 1, 0 },
	{ "btl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xA3 }, I386_MODRM_REG, 0, 1, -1 },
	{ "btl", 2, { I386F_IMM8U, I386F_RM32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xBA }, 4, -1, 1, 0 },
	{ "btsw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xAB }, I386_MODRM_REG, 0, 1, -1 },
	{ "btsw", 2, { I386F_IMM8U, I386F_RM16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xBA }, 5, -1, 1, 0 },
	{ "btsl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xAB }, I386_MODRM_REG, 0, 1, -1 },
	{ "btsl", 2, { I386F_IMM8U, I386F_RM32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xBA }, 5, -1, 1, 0 },
	{ "btrw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xB3 }, I386_MODRM_REG, 0, 1, -1 },
	{ "btrw", 2, { I386F_IMM8U, I386F_RM16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xBA }, 6, -1, 1, 0 },
	{ "btrl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xB3 }, I386_MODRM_REG, 0, 1, -1 },
	{ "btrl", 2, { I386F_IMM8U, I386F_RM32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xBA }, 6, -1, 1, 0 },
	{ "btcw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xBB }, I386_MODRM_REG, 0, 1, -1 },
	{ "btcw", 2, { I386F_IMM8U, I386F_RM16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xBA }, 7, -1, 1, 0 },
	{ "btcl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xBB }, I386_MODRM_REG, 0, 1, -1 },
	{ "btcl", 2, { I386F_IMM8U, I386F_RM32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xBA }, 7, -1, 1, 0 },

	/* Values referenced: [SDM2] Vol.2 Jcc, JMP, CALL, LJMP, LCALL and SETcc instruction pages, Opcode tables (70+cc cb, EB cb, 0F 80+cc cd, E9 cd, E8 cd, E0 cb, E1 cb, E2 cb, E3 cb, FF /4, FF /2, EA cp, 9A cp, FF /5, FF /3, 0F 90+cc /0); j<cc> and set<cc> and cmov<cc>l stand for the sixteen condition codes added to the last opcode byte. */
	{ "j<cc>", 1, { I386F_REL8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0x70, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "j<cc>", 1, { I386F_REL32, I386F_NONE, I386F_NONE }, I386_SZ_MODE, 2, { 0x0F, 0x80 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "jmp", 1, { I386F_REL8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xEB, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "jmp", 1, { I386F_REL32, I386F_NONE, I386F_NONE }, I386_SZ_MODE, 1, { 0xE9, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "jmp", 1, { I386F_IRM32, I386F_NONE, I386F_NONE }, I386_SZ_RM_MODE_GCC, 1, { 0xFF, 0x00 }, 4, -1, 0, -1 },
	{ "jmp", 1, { I386F_IR16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xFF, 0x00 }, 4, -1, 0, -1 },
	{ "jmpw", 1, { I386F_IRM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xFF, 0x00 }, 4, -1, 0, -1 },
	{ "jmpl", 1, { I386F_IRM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xFF, 0x00 }, 4, -1, 0, -1 },
	{ "call", 1, { I386F_REL32, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0xE8, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "callw", 1, { I386F_REL32, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xE8, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "calll", 1, { I386F_REL32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xE8, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "callw", 1, { I386F_IRM16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xFF, 0x00 }, 2, -1, 0, -1 },
	{ "calll", 1, { I386F_IRM32, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xFF, 0x00 }, 2, -1, 0, -1 },
	{ "call", 1, { I386F_IRM32, I386F_NONE, I386F_NONE }, I386_SZ_RM_MODE_GCC, 1, { 0xFF, 0x00 }, 2, -1, 0, -1 },
	{ "call", 1, { I386F_IR16, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xFF, 0x00 }, 2, -1, 0, -1 },
	{ "ljmp", 2, { I386F_FARSEL, I386F_IMMV, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0xEA, 0x00 }, I386_MODRM_NONE, -1, -1, 1 },
	{ "ljmpw", 2, { I386F_FARSEL, I386F_IMMV, I386F_NONE }, I386_SZ_16, 1, { 0xEA, 0x00 }, I386_MODRM_NONE, -1, -1, 1 },
	{ "ljmpl", 2, { I386F_FARSEL, I386F_IMMV, I386F_NONE }, I386_SZ_32, 1, { 0xEA, 0x00 }, I386_MODRM_NONE, -1, -1, 1 },
	{ "ljmp", 1, { I386F_IM, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0xFF, 0x00 }, 5, -1, 0, -1 },
	{ "ljmpw", 1, { I386F_IM, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xFF, 0x00 }, 5, -1, 0, -1 },
	{ "ljmpl", 1, { I386F_IM, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xFF, 0x00 }, 5, -1, 0, -1 },
	{ "lcall", 2, { I386F_FARSEL, I386F_IMMV, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0x9A, 0x00 }, I386_MODRM_NONE, -1, -1, 1 },
	{ "lcallw", 2, { I386F_FARSEL, I386F_IMMV, I386F_NONE }, I386_SZ_16, 1, { 0x9A, 0x00 }, I386_MODRM_NONE, -1, -1, 1 },
	{ "lcalll", 2, { I386F_FARSEL, I386F_IMMV, I386F_NONE }, I386_SZ_32, 1, { 0x9A, 0x00 }, I386_MODRM_NONE, -1, -1, 1 },
	{ "lcall", 1, { I386F_IM, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 1, { 0xFF, 0x00 }, 3, -1, 0, -1 },
	{ "lcallw", 1, { I386F_IM, I386F_NONE, I386F_NONE }, I386_SZ_16, 1, { 0xFF, 0x00 }, 3, -1, 0, -1 },
	{ "lcalll", 1, { I386F_IM, I386F_NONE, I386F_NONE }, I386_SZ_32, 1, { 0xFF, 0x00 }, 3, -1, 0, -1 },
	{ "loop", 1, { I386F_REL8F, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xE2, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "loope", 1, { I386F_REL8F, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xE1, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "loopz", 1, { I386F_REL8F, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xE1, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "loopne", 1, { I386F_REL8F, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xE0, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "loopnz", 1, { I386F_REL8F, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xE0, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "jcxz", 1, { I386F_REL8F, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xE3, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "jecxz", 1, { I386F_REL8F, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xE3, 0x00 }, I386_MODRM_NONE, -1, -1, 0 },
	{ "set<cc>", 1, { I386F_RM8, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0x90 }, 0, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 SGDT, SIDT, LGDT and LIDT instruction pages, Opcode tables (0F 01 /0, /1, /2, /3). */
	{ "sgdt", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 2, { 0x0F, 0x01 }, 0, -1, 0, -1 },
	{ "sgdtw", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0x01 }, 0, -1, 0, -1 },
	{ "sgdtl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0x01 }, 0, -1, 0, -1 },
	{ "sidt", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 2, { 0x0F, 0x01 }, 1, -1, 0, -1 },
	{ "sidtw", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0x01 }, 1, -1, 0, -1 },
	{ "sidtl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0x01 }, 1, -1, 0, -1 },
	{ "lgdt", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 2, { 0x0F, 0x01 }, 2, -1, 0, -1 },
	{ "lgdtw", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0x01 }, 2, -1, 0, -1 },
	{ "lgdtl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0x01 }, 2, -1, 0, -1 },
	{ "lidt", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_MODE_GCC, 2, { 0x0F, 0x01 }, 3, -1, 0, -1 },
	{ "lidtw", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0x01 }, 3, -1, 0, -1 },
	{ "lidtl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0x01 }, 3, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 LTR, FNSAVE, FRSTOR, RDRAND, BSF, BSR, MOVZX, MOVSX and CRC32 instruction pages. */
	{ "ltr", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0x00 }, 3, -1, 0, -1 },
	{ "ltrw", 1, { I386F_RM16, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0x00 }, 3, -1, 0, -1 },
	{ "fnsave", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDD, 0x00 }, 6, -1, 0, -1 },
	{ "frstor", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDD, 0x00 }, 4, -1, 0, -1 },
	{ "rdrand", 1, { I386F_R16, I386F_NONE, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xC7 }, 6, -1, 0, -1 },
	{ "rdrand", 1, { I386F_R32, I386F_NONE, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xC7 }, 6, -1, 0, -1 },
	{ "rdrandw", 1, { I386F_R16, I386F_NONE, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xC7 }, 6, -1, 0, -1 },
	{ "rdrandl", 1, { I386F_R32, I386F_NONE, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xC7 }, 6, -1, 0, -1 },
	{ "bsfw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xBC }, I386_MODRM_REG, 1, 0, -1 },
	{ "bsfl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xBC }, I386_MODRM_REG, 1, 0, -1 },
	{ "bsrw", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xBD }, I386_MODRM_REG, 1, 0, -1 },
	{ "bsrl", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xBD }, I386_MODRM_REG, 1, 0, -1 },
	{ "movzx", 2, { I386F_RM8, I386F_R16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xB6 }, I386_MODRM_REG, 1, 0, -1 },
	{ "movzx", 2, { I386F_R8, I386F_R32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xB6 }, I386_MODRM_REG, 1, 0, -1 },
	{ "movzx", 2, { I386F_R16, I386F_R32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xB7 }, I386_MODRM_REG, 1, 0, -1 },
	{ "movsx", 2, { I386F_RM8, I386F_R16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xBE }, I386_MODRM_REG, 1, 0, -1 },
	{ "movsx", 2, { I386F_R8, I386F_R32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xBE }, I386_MODRM_REG, 1, 0, -1 },
	{ "movsx", 2, { I386F_R16, I386F_R32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xBF }, I386_MODRM_REG, 1, 0, -1 },
	{ "crc32b", 2, { I386F_RM8, I386F_R32, I386F_NONE }, I386_SZ_NONE, 4, { 0xF2, 0x0F, 0x38, 0xF0 }, I386_MODRM_REG, 1, 0, -1 },
	{ "crc32w", 2, { I386F_RM16, I386F_R32, I386F_NONE }, I386_SZ_16, 4, { 0xF2, 0x0F, 0x38, 0xF1 }, I386_MODRM_REG, 1, 0, -1 },
	{ "crc32l", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 4, { 0xF2, 0x0F, 0x38, 0xF1 }, I386_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 CMOVcc, BSWAP, XADD, CMPXCHG and CMPXCHG8B instruction pages, Opcode tables (0F 40+cc /r, 0F C8+rd, 0F C0 /r, 0F C1 /r, 0F B0 /r, 0F B1 /r, 0F C7 /1). */
	{ "cmov<cc>w", 2, { I386F_RM16, I386F_R16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0x40 }, I386_MODRM_REG, 1, 0, -1 },
	{ "cmov<cc>l", 2, { I386F_RM32, I386F_R32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0x40 }, I386_MODRM_REG, 1, 0, -1 },
	{ "bswapl", 1, { I386F_R32, I386F_NONE, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xC8 }, I386_PLUS_R, 0, -1, -1 },
	{ "xaddb", 2, { I386F_R8, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0xC0 }, I386_MODRM_REG, 0, 1, -1 },
	{ "xaddw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xC1 }, I386_MODRM_REG, 0, 1, -1 },
	{ "xaddl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xC1 }, I386_MODRM_REG, 0, 1, -1 },
	{ "cmpxchgb", 2, { I386F_R8, I386F_RM8, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0xB0 }, I386_MODRM_REG, 0, 1, -1 },
	{ "cmpxchgw", 2, { I386F_R16, I386F_RM16, I386F_NONE }, I386_SZ_16, 2, { 0x0F, 0xB1 }, I386_MODRM_REG, 0, 1, -1 },
	{ "cmpxchgl", 2, { I386F_R32, I386F_RM32, I386F_NONE }, I386_SZ_32, 2, { 0x0F, 0xB1 }, I386_MODRM_REG, 0, 1, -1 },
	{ "cmpxchg8b", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0x0F, 0xC7 }, 1, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 FLD, FST/FSTP, FILD, FIST/FISTP instruction pages, Opcode tables (D9 /0, DD /0, D9 C0+i; D9 /2, DD /2, DD D0+i; D9 /3, DD /3, DD D8+i; DF /0, DB /0, DF /5; DF /3, DB /3, DF /7). */
	{ "flds", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD9, 0x00 }, 0, -1, 0, -1 },
	{ "fldl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDD, 0x00 }, 0, -1, 0, -1 },
	{ "fld", 1, { I386F_STI, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xD9, 0xC0 }, I386_PLUS_I, 0, -1, -1 },
	{ "fsts", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD9, 0x00 }, 2, -1, 0, -1 },
	{ "fstl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDD, 0x00 }, 2, -1, 0, -1 },
	{ "fst", 1, { I386F_STI, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDD, 0xD0 }, I386_PLUS_I, 0, -1, -1 },
	{ "fstps", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD9, 0x00 }, 3, -1, 0, -1 },
	{ "fstpl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDD, 0x00 }, 3, -1, 0, -1 },
	{ "fstp", 1, { I386F_STI, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDD, 0xD8 }, I386_PLUS_I, 0, -1, -1 },
	{ "filds", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDF, 0x00 }, 0, -1, 0, -1 },
	{ "fildl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDB, 0x00 }, 0, -1, 0, -1 },
	{ "fildll", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDF, 0x00 }, 5, -1, 0, -1 },
	{ "fistps", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDF, 0x00 }, 3, -1, 0, -1 },
	{ "fistpl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDB, 0x00 }, 3, -1, 0, -1 },
	{ "fistpll", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDF, 0x00 }, 7, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 FADD instruction page, Opcode table (D8 /0, DC /0, D8 C0+i; the DC and DE register forms with a register destination are named as the GNU assembler names them, see the file comment). */
	{ "fadds", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD8, 0x00 }, 0, -1, 0, -1 },
	{ "faddl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDC, 0x00 }, 0, -1, 0, -1 },
	{ "fadd", 2, { I386F_STI, I386F_ST0, I386F_NONE }, I386_SZ_NONE, 2, { 0xD8, 0xC0 }, I386_PLUS_I, 0, -1, -1 },
	{ "fadd", 2, { I386F_ST0, I386F_STI, I386F_NONE }, I386_SZ_NONE, 2, { 0xDC, 0xC0 }, I386_PLUS_I, 1, -1, -1 },
	{ "faddp", 2, { I386F_ST0, I386F_STI, I386F_NONE }, I386_SZ_NONE, 2, { 0xDE, 0xC0 }, I386_PLUS_I, 1, -1, -1 },
	{ "faddp", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDE, 0xC1 }, I386_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 FMUL instruction page, Opcode table (D8 /1, DC /1, D8 C8+i; the DC and DE register forms with a register destination are named as the GNU assembler names them, see the file comment). */
	{ "fmuls", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD8, 0x00 }, 1, -1, 0, -1 },
	{ "fmull", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDC, 0x00 }, 1, -1, 0, -1 },
	{ "fmul", 2, { I386F_STI, I386F_ST0, I386F_NONE }, I386_SZ_NONE, 2, { 0xD8, 0xC8 }, I386_PLUS_I, 0, -1, -1 },
	{ "fmul", 2, { I386F_ST0, I386F_STI, I386F_NONE }, I386_SZ_NONE, 2, { 0xDC, 0xC8 }, I386_PLUS_I, 1, -1, -1 },
	{ "fmulp", 2, { I386F_ST0, I386F_STI, I386F_NONE }, I386_SZ_NONE, 2, { 0xDE, 0xC8 }, I386_PLUS_I, 1, -1, -1 },
	{ "fmulp", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDE, 0xC9 }, I386_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 FSUB instruction page, Opcode table (D8 /4, DC /4, D8 E0+i; the DC and DE register forms with a register destination are named as the GNU assembler names them, see the file comment). */
	{ "fsubs", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD8, 0x00 }, 4, -1, 0, -1 },
	{ "fsubl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDC, 0x00 }, 4, -1, 0, -1 },
	{ "fsub", 2, { I386F_STI, I386F_ST0, I386F_NONE }, I386_SZ_NONE, 2, { 0xD8, 0xE0 }, I386_PLUS_I, 0, -1, -1 },
	{ "fsub", 2, { I386F_ST0, I386F_STI, I386F_NONE }, I386_SZ_NONE, 2, { 0xDC, 0xE0 }, I386_PLUS_I, 1, -1, -1 },
	{ "fsubp", 2, { I386F_ST0, I386F_STI, I386F_NONE }, I386_SZ_NONE, 2, { 0xDE, 0xE0 }, I386_PLUS_I, 1, -1, -1 },
	{ "fsubp", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDE, 0xE1 }, I386_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 FSUBR instruction page, Opcode table (D8 /5, DC /5, D8 E8+i; the DC and DE register forms with a register destination are named as the GNU assembler names them, see the file comment). */
	{ "fsubrs", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD8, 0x00 }, 5, -1, 0, -1 },
	{ "fsubrl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDC, 0x00 }, 5, -1, 0, -1 },
	{ "fsubr", 2, { I386F_STI, I386F_ST0, I386F_NONE }, I386_SZ_NONE, 2, { 0xD8, 0xE8 }, I386_PLUS_I, 0, -1, -1 },
	{ "fsubr", 2, { I386F_ST0, I386F_STI, I386F_NONE }, I386_SZ_NONE, 2, { 0xDC, 0xE8 }, I386_PLUS_I, 1, -1, -1 },
	{ "fsubrp", 2, { I386F_ST0, I386F_STI, I386F_NONE }, I386_SZ_NONE, 2, { 0xDE, 0xE8 }, I386_PLUS_I, 1, -1, -1 },
	{ "fsubrp", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDE, 0xE9 }, I386_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 FDIV instruction page, Opcode table (D8 /6, DC /6, D8 F0+i; the DC and DE register forms with a register destination are named as the GNU assembler names them, see the file comment). */
	{ "fdivs", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD8, 0x00 }, 6, -1, 0, -1 },
	{ "fdivl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDC, 0x00 }, 6, -1, 0, -1 },
	{ "fdiv", 2, { I386F_STI, I386F_ST0, I386F_NONE }, I386_SZ_NONE, 2, { 0xD8, 0xF0 }, I386_PLUS_I, 0, -1, -1 },
	{ "fdiv", 2, { I386F_ST0, I386F_STI, I386F_NONE }, I386_SZ_NONE, 2, { 0xDC, 0xF0 }, I386_PLUS_I, 1, -1, -1 },
	{ "fdivp", 2, { I386F_ST0, I386F_STI, I386F_NONE }, I386_SZ_NONE, 2, { 0xDE, 0xF0 }, I386_PLUS_I, 1, -1, -1 },
	{ "fdivp", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDE, 0xF1 }, I386_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 FDIVR instruction page, Opcode table (D8 /7, DC /7, D8 F8+i; the DC and DE register forms with a register destination are named as the GNU assembler names them, see the file comment). */
	{ "fdivrs", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD8, 0x00 }, 7, -1, 0, -1 },
	{ "fdivrl", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDC, 0x00 }, 7, -1, 0, -1 },
	{ "fdivr", 2, { I386F_STI, I386F_ST0, I386F_NONE }, I386_SZ_NONE, 2, { 0xD8, 0xF8 }, I386_PLUS_I, 0, -1, -1 },
	{ "fdivr", 2, { I386F_ST0, I386F_STI, I386F_NONE }, I386_SZ_NONE, 2, { 0xDC, 0xF8 }, I386_PLUS_I, 1, -1, -1 },
	{ "fdivrp", 2, { I386F_ST0, I386F_STI, I386F_NONE }, I386_SZ_NONE, 2, { 0xDE, 0xF8 }, I386_PLUS_I, 1, -1, -1 },
	{ "fdivrp", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDE, 0xF9 }, I386_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 FCHS, FABS, FXCH, FLDZ, FLD1, FCOM/FCOMP/FCOMPP, FUCOM/FUCOMP/FUCOMPP, FCOMI/FCOMIP and FUCOMI/FUCOMIP pages. */
	{ "fchs", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xD9, 0xE0 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "fabs", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xD9, 0xE1 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "fxch", 1, { I386F_STI, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xD9, 0xC8 }, I386_PLUS_I, 0, -1, -1 },
	{ "fxch", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xD9, 0xC9 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "fldz", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xD9, 0xEE }, I386_MODRM_NONE, -1, -1, -1 },
	{ "fld1", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xD9, 0xE8 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "fcom", 1, { I386F_STI, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xD8, 0xD0 }, I386_PLUS_I, 0, -1, -1 },
	{ "fcom", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xD8, 0xD1 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "fcomp", 1, { I386F_STI, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xD8, 0xD8 }, I386_PLUS_I, 0, -1, -1 },
	{ "fcomp", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xD8, 0xD9 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "fcompp", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDE, 0xD9 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "fucom", 1, { I386F_STI, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDD, 0xE0 }, I386_PLUS_I, 0, -1, -1 },
	{ "fucom", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDD, 0xE1 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "fucomp", 1, { I386F_STI, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDD, 0xE8 }, I386_PLUS_I, 0, -1, -1 },
	{ "fucomp", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDD, 0xE9 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "fucompp", 0, { I386F_NONE, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDA, 0xE9 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "fcomip", 2, { I386F_STI, I386F_ST0, I386F_NONE }, I386_SZ_NONE, 2, { 0xDF, 0xF0 }, I386_PLUS_I, 0, -1, -1 },
	{ "fucomip", 2, { I386F_STI, I386F_ST0, I386F_NONE }, I386_SZ_NONE, 2, { 0xDF, 0xE8 }, I386_PLUS_I, 0, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 FNSTSW, FNSTCW and FLDCW pages, Opcode tables (DF E0, DD /7, D9 /7, D9 /5). */
	{ "fnstsw", 1, { I386F_AX, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 2, { 0xDF, 0xE0 }, I386_MODRM_NONE, -1, -1, -1 },
	{ "fnstsw", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xDD, 0x00 }, 7, -1, 0, -1 },
	{ "fnstcw", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD9, 0x00 }, 7, -1, 0, -1 },
	{ "fldcw", 1, { I386F_M, I386F_NONE, I386F_NONE }, I386_SZ_NONE, 1, { 0xD9, 0x00 }, 5, -1, 0, -1 },

	/* The terminating row. */
	{ NULL, 0, { 0, 0, 0 }, 0, 0, { 0, 0 }, 0, 0, 0, 0 }
};

/*
 * The condition names and aliases of j<cc>, set<cc> and cmov<cc>l, with the tttn field they put in the opcode.
 *
 * Values referenced: [SDM2] Vol.2 Appendix B.1.4.7 "Condition Test (tttn) Field Encodings" (Table B-10) and the
 * Jcc instruction page, which lists each condition under its names (JAE/JNB/JNC, JE/JZ, JP/JPE, ...).
 */
static const struct i386_condition_name i386_condition_aliases[] = {
	{ "o", 0 },
	{ "no", 1 },
	{ "b", 2 },
	{ "c", 2 },
	{ "nae", 2 },
	{ "ae", 3 },
	{ "nb", 3 },
	{ "nc", 3 },
	{ "e", 4 },
	{ "z", 4 },
	{ "ne", 5 },
	{ "nz", 5 },
	{ "be", 6 },
	{ "na", 6 },
	{ "a", 7 },
	{ "nbe", 7 },
	{ "s", 8 },
	{ "ns", 9 },
	{ "p", 10 },
	{ "pe", 10 },
	{ "np", 11 },
	{ "po", 11 },
	{ "l", 12 },
	{ "nge", 12 },
	{ "ge", 13 },
	{ "nl", 13 },
	{ "le", 14 },
	{ "ng", 14 },
	{ "g", 15 },
	{ "nle", 15 },

	/* The terminating row. */
	{ NULL, 0 }
};

/*
 * The name the canonical text gives each condition code: the first name of each pair of the manual.
 *
 * Values referenced: [SDM2] Vol.2 Appendix B.1.4.7, Table B-10.
 */
static const char *const i386_canonical_conditions[16] = {
	"o", "no", "b", "ae", "e", "ne", "be", "a",
	"s", "ns", "p", "np", "l", "ge", "le", "g"
};

/*
 * The register names the parser knows and the id and size of each.
 *
 * Values referenced: [SDM1] Vol.1 3.4.1 "General-Purpose Registers" (Figure 3-4) for the names of the
 * 8-, 16- and 32-bit forms.
 */
static const struct i386_register_name i386_register_names[] = {
	/* The 32-bit general registers. */
	{ "eax", I386_EAX, 4, 0 },
	{ "ecx", I386_ECX, 4, 0 },
	{ "edx", I386_EDX, 4, 0 },
	{ "ebx", I386_EBX, 4, 0 },
	{ "esp", I386_ESP, 4, 0 },
	{ "ebp", I386_EBP, 4, 0 },
	{ "esi", I386_ESI, 4, 0 },
	{ "edi", I386_EDI, 4, 0 },

	/* The 16-bit general registers. */
	{ "ax", I386_EAX, 2, 0 },
	{ "cx", I386_ECX, 2, 0 },
	{ "dx", I386_EDX, 2, 0 },
	{ "bx", I386_EBX, 2, 0 },
	{ "sp", I386_ESP, 2, 0 },
	{ "bp", I386_EBP, 2, 0 },
	{ "si", I386_ESI, 2, 0 },
	{ "di", I386_EDI, 2, 0 },

	/* The 8-bit registers: the low bytes of eax to ebx, then their high bytes. */
	{ "al", I386_EAX, 1, 0 },
	{ "cl", I386_ECX, 1, 0 },
	{ "dl", I386_EDX, 1, 0 },
	{ "bl", I386_EBX, 1, 0 },
	{ "ah", I386_EAX, 1, 1 },
	{ "ch", I386_ECX, 1, 1 },
	{ "dh", I386_EDX, 1, 1 },
	{ "bh", I386_EBX, 1, 1 },

	/* The terminating row. */
	{ NULL, CG_REG_NONE, 0, 0 }
};

/*
 * The names of the relocation modifiers written after '@'.
 *
 * Values referenced: the names of the Intel386 relocation types of [I386ABI] 3.3.1 (PLT32, GOT32, GOTOFF) and
 * of [TLS] 4.3 and 4.4 (the @ntpoff, @indntpoff, @gotntpoff, @tlsgd and @dtpoff expressions).
 */
static const struct i386_modifier_name i386_modifier_names[] = {
	{ "plt", I386_MOD_PLT },
	{ "got", I386_MOD_GOT },
	{ "gotoff", I386_MOD_GOTOFF },
	{ "ntpoff", I386_MOD_NTPOFF },
	{ "gotntpoff", I386_MOD_GOTNTPOFF },
	{ "indntpoff", I386_MOD_INDNTPOFF },
	{ "tlsgd", I386_MOD_TLSGD },
	{ "dtpoff", I386_MOD_DTPOFF },

	/* The terminating row. */
	{ NULL, 0 }
};

/*
 * The registers of 64-bit code and the 64-bit forms of the byte registers, which 32-bit code does not have.
 */
static const char *const i386_unsupported_register_names[] = {
	"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "rip",
	"r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
	"r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d",
	"spl", "bpl", "sil", "dil", NULL
};

/*
 * Instructions whose AT&T size letter may be omitted when an operand determines the size.
 */
static const struct i386_sized_instruction i386_sized_instructions[] = {
	{ "mov", I386_SIZE_ANY, '\0' },
	{ "add", I386_SIZE_ANY, '\0' },
	{ "or", I386_SIZE_ANY, '\0' },
	{ "adc", I386_SIZE_ANY, '\0' },
	{ "sbb", I386_SIZE_ANY, '\0' },
	{ "and", I386_SIZE_ANY, '\0' },
	{ "sub", I386_SIZE_ANY, '\0' },
	{ "xor", I386_SIZE_ANY, '\0' },
	{ "cmp", I386_SIZE_ANY, '\0' },
	{ "test", I386_SIZE_ANY, '\0' },
	{ "neg", I386_SIZE_ANY, '\0' },
	{ "not", I386_SIZE_ANY, '\0' },
	{ "mul", I386_SIZE_ANY, '\0' },
	{ "imul", I386_SIZE_ANY, '\0' },
	{ "div", I386_SIZE_ANY, '\0' },
	{ "idiv", I386_SIZE_ANY, '\0' },
	{ "inc", I386_SIZE_ANY, '\0' },
	{ "dec", I386_SIZE_ANY, '\0' },
	{ "lea", I386_SIZE_ANY, '\0' },
	{ "xchg", I386_SIZE_ANY, '\0' },
	{ "xadd", I386_SIZE_ANY, '\0' },
	{ "cmpxchg", I386_SIZE_ANY, '\0' },
	{ "bt", I386_SIZE_ANY, 'm' },
	{ "bts", I386_SIZE_ANY, 'm' },
	{ "btr", I386_SIZE_ANY, 'm' },
	{ "btc", I386_SIZE_ANY, 'm' },
	{ "bsf", I386_SIZE_ANY, '\0' },
	{ "bsr", I386_SIZE_ANY, '\0' },
	{ "bswap", I386_SIZE_ANY, '\0' },
	{ "cmov<cc>", I386_SIZE_ANY, '\0' },
	{ "push", I386_SIZE_ANY, 'm' },
	{ "pop", I386_SIZE_ANY, 'm' },
	{ "shl", I386_SIZE_DESTINATION, '\0' },
	{ "sal", I386_SIZE_DESTINATION, '\0' },
	{ "shr", I386_SIZE_DESTINATION, '\0' },
	{ "sar", I386_SIZE_DESTINATION, '\0' },
	{ "rol", I386_SIZE_DESTINATION, '\0' },
	{ "ror", I386_SIZE_DESTINATION, '\0' },
	{ "rcl", I386_SIZE_DESTINATION, '\0' },
	{ "rcr", I386_SIZE_DESTINATION, '\0' },
	{ "shld", I386_SIZE_ANY, '\0' },
	{ "shrd", I386_SIZE_ANY, '\0' },
	{ "in", I386_SIZE_IN, '\0' },
	{ "out", I386_SIZE_OUT, '\0' },
	{ "popcnt", I386_SIZE_ANY, '\0' },
	{ "crc32", I386_SIZE_OUT, '\0' },
	{ NULL, 0, '\0' }
};

/*
 * The string instructions, which take the size letters b, w and l.
 *
 * Values referenced: [SDM2] Vol.2 MOVS, CMPS, LODS, STOS, SCAS, INS and OUTS instruction pages.  cmps compares the source
 * with the destination, so AT&T order writes the destination first.
 */
static const struct i386_string_instruction i386_string_instructions[] = {
	{ "movs", { I386_STRING_SOURCE, I386_STRING_DESTINATION } },
	{ "cmps", { I386_STRING_DESTINATION, I386_STRING_SOURCE } },
	{ "lods", { I386_STRING_SOURCE, I386_STRING_ACCUMULATOR } },
	{ "stos", { I386_STRING_ACCUMULATOR, I386_STRING_DESTINATION } },
	{ "scas", { I386_STRING_DESTINATION, I386_STRING_ACCUMULATOR } },
	{ "ins", { I386_STRING_PORT, I386_STRING_DESTINATION } },
	{ "outs", { I386_STRING_SOURCE, I386_STRING_PORT } },

	/* The terminating row. */
	{ NULL, { 0, 0 } }
};

/*
 * The segment registers by name, in hardware number order.
 *
 * Values referenced: [SDM1] Vol.1 3.4.2 "Segment Registers" and [SDM2] Vol.2 MOV instruction page, Opcode table
 * (8C /r, 8E /r: the reg field of the ModRM byte is 0 ES, 1 CS, 2 SS, 3 DS, 4 FS, 5 GS).
 */
static const char *const i386_segment_names[6] = {
	"es", "cs", "ss", "ds", "fs", "gs"
};

static int i386_as_is_tls_reloc(uint32_t type);

/*
 * The assembler part of i386.
 */
const struct as_target_ops i386_as_target_ops = {
	&zc_target_i386,
	"#",
	i386_as_instruction,
	i386_as_apply_fixup,
	i386_as_modifier,
	i386_as_directive,
	i386_as_data_reloc,
	i386_as_fill_code,
	1,
	i386_as_fill_code_at,
	i386_as_is_tls_reloc
};

/* Tells whether an i386 relocation type requires its target symbol to have type STT_TLS. */
static int
i386_as_is_tls_reloc(
	uint32_t type)
{
	/* TLS relocations on i386 (excludes GOT32/GOTOFF and plain data relocations). */
	switch (type) {
	case ZC_R_386_TLS_TPOFF:
	case ZC_R_386_TLS_IE:
	case ZC_R_386_TLS_GOTIE:
	case ZC_R_386_TLS_LE:
	case ZC_R_386_TLS_GD:
	case ZC_R_386_TLS_LDM:
	case ZC_R_386_TLS_GD_32:
	case ZC_R_386_TLS_GD_PUSH:
	case ZC_R_386_TLS_GD_CALL:
	case ZC_R_386_TLS_GD_POP:
	case ZC_R_386_TLS_LDM_32:
	case ZC_R_386_TLS_LDM_PUSH:
	case ZC_R_386_TLS_LDM_CALL:
	case ZC_R_386_TLS_LDM_POP:
	case ZC_R_386_TLS_LDO_32:
	case ZC_R_386_TLS_IE_32:
	case ZC_R_386_TLS_LE_32:
	case ZC_R_386_TLS_DTPMOD32:
	case ZC_R_386_TLS_DTPOFF32:
	case ZC_R_386_TLS_TPOFF32:
	case ZC_R_386_TLS_GOTDESC:
	case ZC_R_386_TLS_DESC_CALL:
	case ZC_R_386_TLS_DESC:
		return 1;
	default:
		return 0;
	}
}

/*
 * Encodes one parsed instruction.
 *
 * The bytes are laid out as prefixes, opcode, then the ModRM, SIB,
 * displacement and immediate built apart in body and appended behind the
 * opcode.  The prefixes are written in this order: the repeat prefix, the
 * segment override, the address-size prefix, the operand-size prefix, LOCK.
 */
int
i386_encode(
	const struct i386_asm_inst *inst,
	struct i386_encoded *out,
	const char **message)
{
	char base[I386_MNEMONIC_SIZE];
	struct i386_encoded body;
	struct i386_asm_inst implied;
	const struct i386_form *form;
	const struct i386_asm_operand *operand;
	const struct i386_asm_operand *memory;
	unsigned condition;
	unsigned reg_field;
	unsigned opcode_addend;
	unsigned operand_index;
	unsigned opcode_index;
	unsigned header_length;
	unsigned fixup_index;
	unsigned mode_bits;
	unsigned operand_size;
	unsigned address_bits;
	unsigned segment;
	unsigned written_bits;
	unsigned char byte;
	int is_condition;
	int implicit_address;
	int known;
	int symbolic;
	int status;

	/* Starts with nothing encoded and no complaint. */
	memset(out, 0, sizeof(*out));
	memset(&body, 0, sizeof(body));
	*message = NULL;

	/* Refuses more operands than any instruction of the table takes. */
	if (inst->operand_count > 3) {
		*message = "too many operands";
		return -1;
	}

	/* Splits a condition mnemonic such as jne into the form name j<cc> and its condition code. */
	condition = 0;
	is_condition = i386_resolve_mnemonic(inst->mnemonic, base, &condition);
	if (is_condition < 0) {
		*message = "unknown instruction";
		return -1;
	}

	/* The operands of a string instruction are those it always uses: checks them and takes them away, keeping what they choose. */
	segment = 0;
	written_bits = 0;
	implied = *inst;
	status = i386_imply_string_operands(&implied, base, &segment, &written_bits, message);
	if (status != 0)
		return -1;
	inst = &implied;

	/* Finds the first form of the mnemonic that takes these operands. */
	form = i386_find_form(inst, base);
	if (form == NULL) {
		*message = i386_ambiguous_size_message(inst, base);
		if (*message != NULL)
			return -1;

		known = i386_mnemonic_known(base);
		*message = "operand combination not supported";
		if (!known)
			*message = "unknown instruction";
		return -1;
	}

	/* Refuses a LOCK prefix on an instruction that cannot be locked. */
	if (inst->lock) {
		status = i386_lock_allowed(form, inst);
		if (!status) {
			*message = "lock prefix needs a read-modify-write instruction with a memory destination";
			return -1;
		}
	}

	/* Refuses a repeat prefix on an instruction that does not take one here. */
	if (inst->rep != 0) {
		status = i386_repeat_allowed(form);
		if (!status) {
			*message = "repeat prefix needs a string instruction, a near return or nop";
			return -1;
		}
	}

	/* Takes the size of the mode, and from it the size of the operands and of the addresses. */
	mode_bits = 32;
	if (inst->code_bits == 16)
		mode_bits = 16;
	operand_size = i386_operand_size(form, inst, mode_bits);

	/* A size prefix word that states the size of the mode is redundant, and data16 or data32 must agree with a size the form has. */
	if (inst->operand_bits == mode_bits || inst->address_bits == mode_bits) {
		*message = "the size prefix word is redundant in this mode";
		return -1;
	}
	if (inst->operand_bits != 0 && operand_size != 0 && operand_size != inst->operand_bits) {
		*message = "the operand-size prefix word does not match the size of the instruction";
		return -1;
	}

	/* A move to the code segment register is refused by the processor. */
	status = i386_moves_to_code_segment(form, inst);
	if (status) {
		*message = "the code segment register cannot be loaded with a move";
		return -1;
	}

	/*
	 * The string instructions of the compiler's 16-bit code address with esi and edi: the address-size prefix is written
	 * when no memory operand says otherwise.
	 */
	implicit_address = 0;
	status = i386_is_string_form(form);
	if (status && inst->gcc16 && mode_bits == 16 && written_bits == 0)
		implicit_address = 1;

	/* Finds the memory operand, which the port register in parentheses is not: its segment override and the size of its address. */
	memory = NULL;
	for (operand_index = 0;
	     operand_index < inst->operand_count;
	     operand_index++) {
		operand = &inst->op[operand_index];
		if (operand->kind == I386_OPD_MEM && memory == NULL && form->operands[operand_index] != I386F_DX)
			memory = operand;
	}
	if (memory != NULL) {
		segment = memory->segment;
		written_bits = memory->addr_bits;
	}
	address_bits = mode_bits;
	if (written_bits != 0)
		address_bits = written_bits;

	/* addr16 or addr32 sets the size of the address; the registers of the address must be of that size. */
	if (inst->address_bits != 0) {
		if (written_bits != 0 && written_bits != inst->address_bits) {
			*message = "the registers of the address do not match the address-size prefix word";
			return -1;
		}
		address_bits = inst->address_bits;
	}

	/* A jump on the count register counts cx with 16-bit addresses and ecx with 32-bit ones. */
	status = i386_count_jump_fits(form, address_bits);
	if (!status) {
		*message = "the jump on the count register is jcxz with 16-bit addresses and jecxz with 32-bit ones";
		return -1;
	}

	/* Takes the reg field, and the register added to the opcode, from the form. */
	reg_field = 0;
	opcode_addend = 0;
	if (form->modrm == I386_MODRM_REG) {
		reg_field = i386_register_field(&inst->op[form->reg_operand]);
	} else if (form->modrm == I386_PLUS_R) {
		opcode_addend = i386_hw_number(&inst->op[form->reg_operand]);
	} else if (form->modrm == I386_PLUS_I) {
		opcode_addend = inst->op[form->reg_operand].st_index;
	} else if (form->modrm >= 0) {
		reg_field = (unsigned)form->modrm;
	}

	/* The condition code is added to the last opcode byte of j<cc>, set<cc> and cmov<cc>l. */
	if (is_condition > 0)
		opcode_addend = condition;

	/* Builds the ModRM, SIB and displacement of the register or memory operand. */
	if (form->rm_operand >= 0) {
		status = i386_emit_modrm(&body, reg_field, &inst->op[form->rm_operand], address_bits);
		if (status != 0) {
			*message = i386_error_message(status);
			return -1;
		}
	}

	/* Builds the immediate or the rel16 or rel32 field. */
	if (form->imm_operand >= 0) {
		status = i386_emit_immediate(&body, form, inst, operand_size, address_bits);
		if (status != 0) {
			*message = i386_error_message(status);
			return -1;
		}
	}

	/* A far pointer has its selector after the offset; one that still holds a symbol must fold to a number from 0 to 65535 by the end of the assembly. */
	if (form->operands[0] == I386F_FARSEL) {
		symbolic = i386_is_symbolic(&inst->op[0].expr);
		if (symbolic) {
			if (inst->op[0].expr.modifier != 0) {
				*message = i386_error_message(I386_ERR_MODIFIER);
				return -1;
			}
			i386_add_fixup(&body, body.length, 2, 0, ZC_R_386_16, &inst->op[0].expr);
			body.fixups[body.fixup_count - 1].flags = AS_FIXUP_FOLD_ONLY | AS_FIXUP_UNSIGNED;
			i386_put_bytes(&body, 0, 2);
		} else {
			i386_put_bytes(&body, (uint64_t)inst->op[0].expr.value, 2);
		}
	}

	/* Writes the prefixes in a fixed order: repeat, segment, address size, operand size, LOCK. */
	if (inst->rep != 0)
		i386_put_bytes(out, inst->rep, 1);
	if (segment != 0)
		i386_put_bytes(out, i386_segment_prefix(segment), 1);
	if (address_bits != mode_bits || implicit_address)
		i386_put_bytes(out, I386_PREFIX_ADDRESS_SIZE, 1);
	if ((operand_size != 0 && operand_size != mode_bits) || (operand_size == 0 && inst->operand_bits != 0))
		i386_put_bytes(out, I386_PREFIX_OPERAND_SIZE, 1);
	if (inst->lock)
		i386_put_bytes(out, I386_PREFIX_LOCK, 1);

	/* Writes the opcode, adding the condition, register or st(i) number to its last byte. */
	for (opcode_index = 0;
	     opcode_index < form->opcode_length;
	     opcode_index++) {
		byte = form->opcode[opcode_index];
		if (opcode_index + 1 == form->opcode_length)
			byte = (unsigned char)(byte + opcode_addend);
		i386_put_bytes(out, byte, 1);
	}

	/* Appends the ModRM, SIB, displacement and immediate behind the opcode. */
	header_length = out->length;
	if (header_length + body.length > I386_MAX_INSTRUCTION)
		zc_internal_error(__FILE__, __LINE__, "instruction longer than 15 bytes");
	memcpy(out->bytes + header_length, body.bytes, body.length);
	out->length = header_length + body.length;

	/* Moves the fixups behind the header and gives each PC-relative one its distance to the end of the instruction. */
	out->fixup_count = body.fixup_count;
	for (fixup_index = 0;
	     fixup_index < body.fixup_count;
	     fixup_index++) {
		out->fixups[fixup_index] = body.fixups[fixup_index];
		out->fixups[fixup_index].offset += header_length;
		if (out->fixups[fixup_index].pc_relative)
			out->fixups[fixup_index].pc_bias = -(int64_t)(out->length - out->fixups[fixup_index].offset);
	}

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Returns the size of the operands of an instruction, 0 for an instruction that has none: 16 or 32 bits.
 *
 * A form that is not tied to a number of bits has the size of the mode; a bare call, ret or indirect branch
 * through memory has 32 bits in the mode of the compiler's 16-bit code (.code16gcc); an indirect branch through a
 * register has the size of the register.
 *
 * Values referenced: [SDM2] Vol.2 2.1.1 (the operand-size prefix) and the CALL, JMP and RET instruction pages.
 */
static unsigned
i386_operand_size(
	const struct i386_form *form,
	const struct i386_asm_inst *inst,
	unsigned mode_bits)
{
	unsigned size;

	/* A size written in the form is the size. */
	size = form->operand_size;
	if (size == I386_SZ_NONE || size == I386_SZ_16 || size == I386_SZ_32)
		return size;

	/* An indirect branch through a register has the size of the register: the form's register is 32 bits. */
	if (size == I386_SZ_RM_MODE_GCC && inst->op[form->rm_operand].kind == I386_OPD_REG)
		return 32;

	/* data16 or data32 sets the size of the others. */
	if (inst->operand_bits != 0)
		return inst->operand_bits;

	/* The others are the size of the mode, with the compiler's mode making call and ret 32 bits. */
	if (size == I386_SZ_MODE)
		return mode_bits;
	if (inst->gcc16 && mode_bits == 16)
		return 32;
	return mode_bits;
}

/*
 * Returns the prefix byte of a segment override.
 *
 * Values referenced: [SDM2] Vol.2 2.1.1 Instruction Prefixes (group 2: 26 ES, 2E CS, 36 SS, 3E DS, 64 FS, 65 GS).
 */
static unsigned
i386_segment_prefix(
	unsigned segment)
{
	static const unsigned char prefixes[6] = { 0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65 };

	/* The segments are numbered from ES as 1. */
	if (segment < I386_SEGMENT_ES || segment > I386_SEGMENT_GS)
		zc_internal_error(__FILE__, __LINE__, "segment override out of range");
	return prefixes[segment - I386_SEGMENT_ES];
}

/*
 * Parses one AT&T operand (register, $immediate, memory, branch target): 0, or -1 after a diagnostic.
 *
 * A bare expression (no register, no '$') is a branch target when it stands
 * alone and an absolute memory address under a segment override.
 */
int
i386_parse_operand(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct i386_asm_operand *operand)
{
	struct as_token token;
	char name[16];
	char lowered[16];
	const char *folded;
	unsigned segment;
	int status;
	int accepted;

	/* Starts from an operand that is nothing yet, with the scale a memory operand has when none is written. */
	memset(operand, 0, sizeof(*operand));
	operand->scale = 1;

	/* Looks at how the operand begins. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;

	/* A '$' begins an immediate: an expression. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '$') {
		as_lex_next(lex, &token);
		status = as_parse_expr(ctx, lex, &operand->expr);
		if (status != 0)
			return -1;
		operand->kind = I386_OPD_IMM;
		return 0;
	}

	/* A '*' marks an indirect call or jump; the register or memory operand follows. */
	if (token.kind == AS_TOK_PUNCT && token.punct == '*') {
		as_lex_next(lex, &token);
		operand->indirect = 1;
		status = as_lex_peek(lex, &token);
		if (status != 0)
			return -1;
	}

	/* Anything but '%' begins a memory operand or a branch target. */
	if (token.kind != AS_TOK_PUNCT || token.punct != '%') {
		status = i386_parse_memory(ctx, lex, operand);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Reads the name after the '%'. */
	as_lex_next(lex, &token);
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_NAME || token.length >= sizeof(name)) {
		zc_error(as_diag(ctx), as_location(ctx), "expected a register name after '%%'");
		return -1;
	}
	memcpy(name, token.text, token.length);
	name[token.length] = '\0';

	/* Registers are read in any case; the messages keep the written name. */
	folded = i386_fold_word(name, lowered, sizeof(lowered));

	/* A segment register followed by ':' overrides the segment of the memory operand that follows; alone it is an operand. */
	segment = i386_segment_number(folded);
	if (segment != 0) {
		accepted = as_lex_accept(lex, ':');
		if (!accepted) {
			operand->kind = I386_OPD_SREG;
			operand->reg = segment - I386_SEGMENT_ES;
			return 0;
		}
		operand->segment = segment;
		status = i386_parse_memory(ctx, lex, operand);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A control register: cr0, cr2, cr3 or cr4. */
	if (folded[0] == 'c' && folded[1] == 'r' && (folded[2] == '0' || folded[2] == '2' || folded[2] == '3' || folded[2] == '4') && folded[3] == '\0') {
		operand->kind = I386_OPD_CREG;
		operand->reg = (cg_reg)(folded[2] - '0');
		return 0;
	}

	/* Anything else is a register. */
	status = i386_parse_register(ctx, lex, name, operand);
	if (status != 0)
		return -1;

	/* Succeeded: the register operand is parsed. */
	return 0;
}

/*
 * Writes the canonical text of an instruction.
 *
 * The text is the mnemonic (condition names in their first spelling), a tab
 * and the operands separated by ", ", in AT&T order; an instruction with no
 * operand has no tab, and a LOCK prefix is written "lock " before the
 * mnemonic.  Registers are written with '%', immediates as '$' and a
 * decimal number, memory as disp(base,index,scale) with the displacement
 * left out when it is 0 and a base or an index is present, a branch target
 * as .+N or .-N, and an indirect operand with a leading '*'.  An expression
 * that holds a symbol is written sym<id>, then +N or -N when the number is
 * not 0; the decoder has no symbols, so this form is only for reading.
 * Returns 0, or -1 when size is too small.
 */
int
i386_format_inst(
	const struct i386_asm_inst *inst,
	char *text,
	size_t size)
{
	char name[I386_MNEMONIC_SIZE];
	size_t used;
	unsigned operand_index;
	int status;

	/* Starts with an empty text. */
	if (size == 0)
		return -1;
	text[0] = '\0';
	used = 0;

	/* A repeat prefix is a word of its own before the mnemonic, and so is a LOCK prefix. */
	if (inst->rep != 0) {
		if (inst->rep == I386_PREFIX_REPNE)
			status = i386_text_append(text, size, &used, "repne ");
		else
			status = i386_text_append(text, size, &used, "rep ");
		if (status != 0)
			return -1;
	}
	if (inst->lock) {
		status = i386_text_append(text, size, &used, "lock ");
		if (status != 0)
			return -1;
	}

	/* Writes the mnemonic with the condition in its canonical spelling. */
	status = i386_format_mnemonic(inst->mnemonic, name, sizeof(name));
	if (status != 0)
		return -1;
	status = i386_text_append(text, size, &used, name);
	if (status != 0)
		return -1;

	/* Writes the tab and the operands, separated by commas. */
	for (operand_index = 0;
	     operand_index < inst->operand_count;
	     operand_index++) {
		if (operand_index == 0)
			status = i386_text_append(text, size, &used, "\t");
		else
			status = i386_text_append(text, size, &used, ", ");
		if (status != 0)
			return -1;
		status = i386_format_operand(inst, &inst->op[operand_index], text, size, &used);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the text is complete. */
	return 0;
}

/*
 * Parses, encodes and emits one instruction line.
 *
 * A leading "lock", "rep", "repe", "repz", "repne", "repnz", "data16",
 * "data32", "addr16" or "addr32" is a prefix word: the real mnemonic follows
 * it.  Prefix words with nothing after them are their bytes
 * alone.  The instruction is written in the mode the last .code16, .code16gcc,
 * .code32 or .code64 set; 64-bit code is handed to the x86_64 encoder.
 * data16 and data32 set the size of its operands, addr16 and addr32 the size
 * of its address.  The mnemonic and the prefix words are read in any case.
 */
int
i386_as_instruction(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex)
{
	struct i386_asm_inst inst;
	struct i386_encoded encoded;
	struct as_fixup fixup;
	struct as_token token;
	struct as_relax_request request;
	char name[I386_MNEMONIC_SIZE];
	char lowered[I386_MNEMONIC_SIZE];
	const struct zc_target *target;
	const struct as_expr *candidate;
	const char *message;
	const char *prefix_word;
	const char *folded;
	uint64_t start;
	int64_t mode;
	unsigned fixup_index;
	unsigned prefix_byte;
	unsigned prefix_bits;
	unsigned written_count;
	unsigned char written[4];
	int twice;
	int at_end;
	int accepted;
	int status;

	/* The 64-bit code (.code64) is the x86_64 encoder's. */
	mode = as_get_state(ctx, I386_MODE_SLOT);
	if (mode == I386_MODE_64)
		return x64_as_target_ops.instruction(ctx, mnemonic, lex);

	/* Starts from an instruction with no operands, in the mode the directives set. */
	memset(&inst, 0, sizeof(inst));
	inst.code_bits = 32;
	if (mode == I386_MODE_16 || mode == I386_MODE_16GCC)
		inst.code_bits = 16;
	inst.gcc16 = (mode == I386_MODE_16GCC);

	/* A lock, repeat or size prefix is written as its own word before the mnemonic of the instruction it prefixes; each kind once. */
	written_count = 0;
	for (;;) {
		prefix_word = mnemonic;
		folded = i386_fold_word(prefix_word, lowered, sizeof(lowered));
		prefix_byte = i386_prefix_word(folded, &prefix_bits);
		if (prefix_byte == 0)
			break;
		if (prefix_byte == I386_PREFIX_LOCK)
			twice = inst.lock;
		else if (prefix_byte == I386_PREFIX_OPERAND_SIZE)
			twice = (inst.operand_bits != 0);
		else if (prefix_byte == I386_PREFIX_ADDRESS_SIZE)
			twice = (inst.address_bits != 0);
		else
			twice = (inst.rep != 0);
		if (twice) {
			zc_error(as_diag(ctx), as_location(ctx), "the prefix '%s' is written twice", prefix_word);
			return -1;
		}
		if (prefix_byte == I386_PREFIX_LOCK)
			inst.lock = 1;
		else if (prefix_byte == I386_PREFIX_OPERAND_SIZE)
			inst.operand_bits = prefix_bits;
		else if (prefix_byte == I386_PREFIX_ADDRESS_SIZE)
			inst.address_bits = prefix_bits;
		else
			inst.rep = prefix_byte;
		written[written_count++] = (unsigned char)prefix_byte;

		/* Prefix words with nothing after them are their bytes alone, in the order written; lock is the last of them, and does not go with a repeat. */
		at_end = as_lex_at_end(lex);
		if (at_end) {
			if (inst.lock && (prefix_byte != I386_PREFIX_LOCK || inst.rep != 0)) {
				zc_error(as_diag(ctx), as_location(ctx), "the prefix 'lock' needs an instruction");
				return -1;
			}
			as_emit_bytes(ctx, written, written_count);
			return 0;
		}

		/* Reads the word that follows. */
		status = as_lex_next(lex, &token);
		if (status != 0)
			return -1;
		if (token.kind != AS_TOK_NAME || token.length >= sizeof(name)) {
			zc_error(as_diag(ctx), as_location(ctx), "expected an instruction after '%s'", prefix_word);
			return -1;
		}
		memcpy(name, token.text, token.length);
		name[token.length] = '\0';
		mnemonic = name;
	}

	/* The encoder is given the mnemonic in lower case; the messages keep the written one. */
	inst.mnemonic = i386_fold_word(mnemonic, lowered, sizeof(lowered));

	/* Reads the operands, separated by commas. */
	at_end = as_lex_at_end(lex);
	while (!at_end) {
		if (inst.operand_count == 3) {
			zc_error(as_diag(ctx), as_location(ctx), "too many operands for '%s'", mnemonic);
			return -1;
		}
		status = i386_parse_operand(ctx, lex, &inst.op[inst.operand_count]);
		if (status != 0)
			return -1;
		inst.operand_count++;
		accepted = as_lex_accept(lex, ',');
		if (!accepted)
			break;
	}

	/*
	 * An immediate that may end up a constant of a signed byte takes the short form or the wide one as the layout
	 * decides.  The 16-bit and 32-bit code of an x86_64 object takes the wide one, and the near form of a jump
	 * below: its bytes do not change when its 64-bit code is relaxed.
	 */
	candidate = NULL;
	if (ctx->relax != NULL && as_target(ctx)->arch != ZC_ARCH_X86_64 && inst.operand_bits == 0 && inst.address_bits == 0)
		candidate = i386_relax_candidate(&inst);
	if (candidate != NULL) {
		memset(&request, 0, sizeof(request));
		request.kind = AS_RELAX_IMM8;
		request.expr = *candidate;
		inst.relax_short = as_relax_item(ctx, &request);
	}

	/* A jump to a label takes the short form or the near one as the layout decides, or the near one in one pass, in an x86_64 object or after a size prefix word. */
	candidate = NULL;
	if (ctx->relax != NULL && as_target(ctx)->arch != ZC_ARCH_X86_64 && inst.operand_bits == 0 && inst.address_bits == 0)
		candidate = i386_branch_candidate(&inst);
	if (candidate != NULL) {
		memset(&request, 0, sizeof(request));
		request.kind = AS_RELAX_BRANCH8;
		request.expr = *candidate;
		request.short_length = I386_SHORT_BRANCH_LENGTH;
		inst.relax_short = as_relax_item(ctx, &request);
	}

	/* Encodes the instruction. */
	status = i386_encode(&inst, &encoded, &message);
	if (status != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "%s: '%s'", message, mnemonic);
		return -1;
	}

	/* Appends the bytes to the current section. */
	start = as_offset(ctx);
	as_emit_bytes(ctx, encoded.bytes, encoded.length);

	/* Registers the fields that hold symbols; a PC-relative one counts from the end of the instruction. */
	for (fixup_index = 0;
	     fixup_index < encoded.fixup_count;
	     fixup_index++) {
		memset(&fixup, 0, sizeof(fixup));
		fixup.offset = start + encoded.fixups[fixup_index].offset;
		fixup.reloc_type = encoded.fixups[fixup_index].reloc_type;
		fixup.expr = encoded.fixups[fixup_index].expr;
		fixup.expr.value += encoded.fixups[fixup_index].pc_bias;
		fixup.pc_relative = encoded.fixups[fixup_index].pc_relative;
		fixup.size = encoded.fixups[fixup_index].size;
		fixup.flags = encoded.fixups[fixup_index].flags;

		/* The linker makes the GOT slot for the symbol, so a label of this object is named itself, not by its section and offset. */
		if (fixup.reloc_type == ZC_R_386_GOT32)
			fixup.flags |= AS_FIXUP_KEEP_SYMBOL;

		/* A reference to the global offset table counts from the place, not from the symbol. */
		i386_convert_got_fixup(ctx, &fixup, encoded.fixups[fixup_index].offset);

		/* The 16-bit and 32-bit code of an x86_64 object takes the x86_64 relocation of the same field. */
		target = as_target(ctx);
		if (target->arch == ZC_ARCH_X86_64) {
			status = i386_x64_fixup(ctx, &fixup);
			if (status != 0)
				return -1;
		}
		as_add_fixup(ctx, &fixup);
	}

	/* Succeeded: the instruction is in the section. */
	return 0;
}

/*
 * Returns the prefix byte a prefix word stands for: 0xF0 for lock, 0xF3 for rep, repe and repz, 0xF2 for repne
 * and repnz, 0x66 for data16 and data32, 0x67 for addr16 and addr32, and 0 for any other word.  *bits is the
 * size a size prefix word sets, 16 or 32, and 0 for the others.
 *
 * Values referenced: [SDM2] Vol.2 2.1.1 Instruction Prefixes (group 1: F0 LOCK, F2 REPNE, F3 REP and REPE;
 * group 3: 66 operand-size override; group 4: 67 address-size override).
 */
static unsigned
i386_prefix_word(
	const char *word,
	unsigned *bits)
{
	static const struct {
		const char *name;
		unsigned byte;
		unsigned bits;
	} words[] = {
		{ "lock", I386_PREFIX_LOCK, 0 },
		{ "rep", I386_PREFIX_REP, 0 },
		{ "repe", I386_PREFIX_REP, 0 },
		{ "repz", I386_PREFIX_REP, 0 },
		{ "repne", I386_PREFIX_REPNE, 0 },
		{ "repnz", I386_PREFIX_REPNE, 0 },
		{ "data16", I386_PREFIX_OPERAND_SIZE, 16 },
		{ "data32", I386_PREFIX_OPERAND_SIZE, 32 },
		{ "addr16", I386_PREFIX_ADDRESS_SIZE, 16 },
		{ "addr32", I386_PREFIX_ADDRESS_SIZE, 32 },
		{ NULL, 0, 0 }
	};
	unsigned index;
	int different;

	/* Compares the word with each prefix word. */
	for (index = 0;
	     words[index].name != NULL;
	     index++) {
		different = strcmp(word, words[index].name);
		if (different == 0) {
			*bits = words[index].bits;
			return words[index].byte;
		}
	}

	/* The word is no prefix. */
	*bits = 0;
	return 0;
}

/*
 * Patches a fixup resolved inside the object, or keeps GOT and TLS ones as relocations.
 *
 * Values referenced: [I386ABI] 3.3.1 Relocation Types, Table 3.6 (the field size and the
 * calculation of each type), and [TLS] 4 for the TLS types.
 */
int
i386_as_apply_fixup(
	struct as_ctx *ctx,
	const struct as_fixup *fixup,
	unsigned char *place,
	int64_t value)
{
	int64_t minimum;
	int64_t maximum;
	unsigned size;

	/* Takes the size and the range of values of each type that can be written here. */
	switch (fixup->reloc_type) {
	case ZC_R_386_8:
		size = 1;
		minimum = -128;
		maximum = 255;
		break;

	case ZC_R_386_16:
		size = 2;
		minimum = -32768;
		maximum = 65535;
		break;

	case ZC_R_386_32:
		size = 4;
		minimum = -2147483647 - 1;
		maximum = 4294967295;
		break;

	case ZC_R_386_PC32:
	case ZC_R_386_PLT32:
		size = 4;
		minimum = -2147483647 - 1;
		maximum = 2147483647;
		break;

	case ZC_R_386_PC8:
		size = 1;
		minimum = -128;
		maximum = 127;
		break;

	case ZC_R_386_PC16:
		size = 2;
		minimum = -32768;
		maximum = 32767;
		break;

	case ZC_R_386_GOT32:
	case ZC_R_386_GOTOFF:
	case ZC_R_386_GOTPC:
	case ZC_R_386_TLS_IE:
	case ZC_R_386_TLS_GOTIE:
	case ZC_R_386_TLS_LE:
	case ZC_R_386_TLS_GD:
	case ZC_R_386_TLS_LDO_32:
		/* The linker computes these (GOT slots and offsets, TLS offsets), so they stay relocations. */
		return 1;

	default:
		zc_error(as_diag(ctx), as_location(ctx), "relocation type %u cannot be resolved by the assembler", (unsigned)fixup->reloc_type);
		return -1;
	}

	/* The field must be the size the type writes. */
	if (fixup->size != size) {
		zc_error(as_diag(ctx), as_location(ctx), "relocation type %u does not fit a field of %u bytes", (unsigned)fixup->reloc_type, fixup->size);
		return -1;
	}

	/* A 32-bit PC-relative field is the distance modulo 2^32, read as a signed number, so a jump backward by 2^31 or more reaches the same place as one forward. */
	if (fixup->reloc_type == ZC_R_386_PC32 || fixup->reloc_type == ZC_R_386_PLT32) {
		value = (int64_t)((uint64_t)value & 0xFFFFFFFFU);
		if (value >= ((int64_t)1 << 31))
			value -= (int64_t)1 << 32;
	}

	/* Refuses a value the field cannot hold. */
	if (value < minimum || value > maximum) {
		zc_error(as_diag(ctx), as_location(ctx), "value %ld does not fit in %u bytes", (long)value, size);
		return -1;
	}

	/* Writes the value, least significant byte first. */
	zc_put_le(place, (uint64_t)value, size);

	/* Succeeded: the field is written. */
	return 0;
}

/*
 * Maps @PLT, @GOT, @GOTOFF and the TLS modifiers to their numbers, 0 when unknown.
 */
unsigned
i386_as_modifier(
	const char *name)
{
	const struct i386_modifier_name *entry;
	int equal;

	/* Looks the name up without regard to case. */
	for (entry = i386_modifier_names;
	     entry->name != NULL;
	     entry++) {
		equal = i386_names_equal_folded(name, entry->name);
		if (equal)
			return entry->number;
	}

	/* The target has no such modifier (@tlsldm and @tpoff are not used). */
	return 0;
}

/*
 * Handles the directives of the target: .code16, .code16gcc, .code32 and .code64 (the mode of the instructions
 * that follow, which section changes leave as it is), and .att_syntax, which is the only syntax there is; any other
 * directive is the core's.
 */
int
i386_as_directive(
	struct as_ctx *ctx,
	const char *name,
	struct as_lexer *lex)
{
	struct as_token token;
	int different;
	int status;

	/* The modes take no operand: the lexer is not read. */
	different = strcmp(name, "code32");
	if (different == 0) {
		as_set_state(ctx, I386_MODE_SLOT, I386_MODE_32);
		return 1;
	}
	different = strcmp(name, "code16");
	if (different == 0) {
		as_set_state(ctx, I386_MODE_SLOT, I386_MODE_16);
		return 1;
	}
	different = strcmp(name, "code16gcc");
	if (different == 0) {
		as_set_state(ctx, I386_MODE_SLOT, I386_MODE_16GCC);
		return 1;
	}

	/* The 64-bit mode: the x86_64 encoder writes its instructions. */
	different = strcmp(name, "code64");
	if (different == 0) {
		as_set_state(ctx, I386_MODE_SLOT, I386_MODE_64);
		return 1;
	}

	/* The AT&T syntax is the one the assembler reads; "prefix" is what it means by default. */
	different = strcmp(name, "att_syntax");
	if (different == 0) {
		status = as_lex_at_end(lex);
		if (status)
			return 1;
		status = as_lex_next(lex, &token);
		if (status != 0)
			return -1;
		if (token.kind == AS_TOK_NAME && token.length == 6 && memcmp(token.text, "prefix", 6) == 0)
			return 1;
		zc_error(as_diag(ctx), as_location(ctx), "only '.att_syntax prefix' is supported");
		return -1;
	}

	/* Intel syntax is not read. */
	different = strcmp(name, "intel_syntax");
	if (different == 0) {
		zc_error(as_diag(ctx), as_location(ctx), "the Intel syntax is not supported");
		return -1;
	}

	/* Any other directive is the core's. */
	return 0;
}

/*
 * Returns the relocation of a data directive of size bytes, 0 when none exists.
 *
 * Values referenced: [I386ABI] 3.3.1 Table 3.6 (R_386_8, 16, 32, PC8, PC16, PC32 and GOTOFF).
 */
uint32_t
i386_as_data_reloc(
	unsigned size,
	int pc_relative,
	unsigned modifier)
{
	/* The one modifier a data value may carry is the offset from the global offset table. */
	if (modifier == I386_MOD_GOTOFF) {
		if (pc_relative)
			return 0;
		if (size == 4)
			return ZC_R_386_GOTOFF;
		return 0;
	}
	if (modifier != 0)
		return 0;

	/* A PC-relative data value. */
	if (pc_relative) {
		if (size == 1)
			return ZC_R_386_PC8;
		if (size == 2)
			return ZC_R_386_PC16;
		if (size == 4)
			return ZC_R_386_PC32;
		return 0;
	}

	/* An absolute data value. */
	if (size == 1)
		return ZC_R_386_8;
	if (size == 2)
		return ZC_R_386_16;
	if (size == 4)
		return ZC_R_386_32;

	/* Any other size has no relocation. */
	return 0;
}

/*
 * Fills code padding with nop bytes.
 *
 * Values referenced: [SDM2] Vol.2 NOP instruction page (90 is the one-byte no-operation).
 */
int
i386_as_fill_code(
	unsigned char *out,
	size_t size)
{
	/* Every padding byte is the one-byte no-operation. */
	memset(out, 0x90, size);

	/* Succeeded: any size can be filled. */
	return 0;
}

/*
 * Fills code padding with the no-operation instructions of the mode in force.
 *
 * In 32-bit code every byte is the one-byte no-operation.  In 16-bit code the instructions are the ones LLVM writes
 * for it: 90, 66 90, 8D 74 00 (lea si, [si+0]) and 8D B4 00 00 (lea si, [si+0] with a 16-bit displacement); a
 * longer padding is made of as many of the four-byte one as it holds, then the rest.
 *
 * Values referenced: [SDM2] Vol.2 NOP instruction page (90, 66 90) and LEA instruction page (8D /r).
 */
int
i386_as_fill_code_at(
	struct as_ctx *ctx,
	unsigned char *out,
	size_t size)
{
	static const unsigned char nops16[4][4] = {
		{ 0x90, 0x00, 0x00, 0x00 },
		{ 0x66, 0x90, 0x00, 0x00 },
		{ 0x8D, 0x74, 0x00, 0x00 },
		{ 0x8D, 0xB4, 0x00, 0x00 }
	};
	int64_t mode;
	size_t chunk;

	/* Any mode but the 16-bit ones pads with the one-byte instruction. */
	mode = as_get_state(ctx, I386_MODE_SLOT);
	if (mode != I386_MODE_16 && mode != I386_MODE_16GCC)
		return i386_as_fill_code(out, size);

	/* Takes the longest instruction that fits, four bytes at most, until nothing is left. */
	while (size > 0) {
		chunk = size;
		if (chunk > 4)
			chunk = 4;
		memcpy(out, nops16[chunk - 1], chunk);
		out += chunk;
		size -= chunk;
	}

	/* Succeeded: any size can be filled. */
	return 0;
}

/*
 * Turns a 32-bit field that names the global offset table into R_386_GOTPC.
 * field_offset is the distance from the start of the instruction to the field.
 *
 * The relocation is the table's address plus the addend less the place, so
 * the addend must add the distance from the start of the instruction to the
 * field to what the expression holds: the expression counts from the start
 * of the instruction (the value of '.' there), the relocation from the field.
 *
 * Values referenced: [I386ABI] 3.3.1 Table 3.6 (R_386_GOTPC: GOT + A - P).
 */
static void
i386_convert_got_fixup(
	const struct as_ctx *ctx,
	struct as_fixup *fixup,
	unsigned field_offset)
{
	const struct as_symbol *symbol;
	int different;

	/* Only an absolute 32-bit field of a plain symbol is a reference to the table. */
	if (fixup->reloc_type != ZC_R_386_32)
		return;
	if (fixup->pc_relative)
		return;
	if (fixup->expr.symbol == 0)
		return;
	if (fixup->expr.minus_symbol != 0)
		return;
	if (fixup->expr.modifier != 0)
		return;

	/* The symbol must be the table's. */
	symbol = zc_vec_at(&ctx->symbols, fixup->expr.symbol - 1);
	different = strcmp(symbol->name, I386_GOT_SYMBOL);
	if (different != 0)
		return;

	/* The distance from the start of the instruction to the field is the offset the encoder gave it. */
	fixup->reloc_type = ZC_R_386_GOTPC;
	fixup->expr.value += field_offset;
}

/*
 * Gives a fixup of the 16-bit or 32-bit code of an x86_64 object (.code16, .code32) the x86_64 relocation that
 * patches the same field in the same way: 0, or -1 after a diagnostic.  The x86_64 object has no global offset table
 * or TLS model for such code, so a modifier or a type of those is refused.
 *
 * Values referenced: [I386ABI] 3.3.1 Table 3.6 and [X64] 4.4.1 Table 4.9 (8, 16, 32, PC8, PC16, PC32 and PLT32 of
 * both: S + A or S + A - P in a field of 1, 2 or 4 bytes).
 */
static int
i386_x64_fixup(
	struct as_ctx *ctx,
	struct as_fixup *fixup)
{
	uint32_t type;

	/* A modifier was read by the x86_64 part, so it means nothing to this encoding. */
	if (fixup->expr.modifier != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "a modifier is not supported in 16-bit or 32-bit code of an x86_64 object");
		return -1;
	}

	/* The types whose calculation is the same in both. */
	switch (fixup->reloc_type) {
	case ZC_R_386_8:
		type = ZC_R_X86_64_8;
		break;

	case ZC_R_386_16:
		type = ZC_R_X86_64_16;
		break;

	case ZC_R_386_32:
		type = ZC_R_X86_64_32;
		break;

	case ZC_R_386_PC8:
		type = ZC_R_X86_64_PC8;
		break;

	case ZC_R_386_PC16:
		type = ZC_R_X86_64_PC16;
		break;

	case ZC_R_386_PC32:
	case ZC_R_386_PLT32:
		type = ZC_R_X86_64_PC32;
		break;

	default:
		zc_error(as_diag(ctx), as_location(ctx), "relocation type %u is not supported in 16-bit or 32-bit code of an x86_64 object", (unsigned)fixup->reloc_type);
		return -1;
	}

	/* Succeeded: the field takes the x86_64 type. */
	fixup->reloc_type = type;
	return 0;
}

/*
 * Finds the first form of mnemonic with size suffix letter whose operands match.
 */
static const struct i386_form *
i386_find_suffixed_form(
	const struct i386_asm_inst *inst,
	const char *mnemonic,
	char letter)
{
	const struct i386_form *form;
	char suffixed[I386_MNEMONIC_SIZE];
	size_t length;
	int different;
	int matched;

	length = strlen(mnemonic);
	if (letter == '\0' || length + 2U > sizeof(suffixed))
		return NULL;

	memcpy(suffixed, mnemonic, length);
	suffixed[length] = letter;
	suffixed[length + 1U] = '\0';

	for (form = i386_forms;
	     form->mnemonic != NULL;
	     form++) {
		different = strcmp(form->mnemonic, suffixed);
		if (different != 0)
			continue;
		matched = i386_form_matches(form, inst);
		if (matched)
			return form;
	}

	return NULL;
}

/*
 * Returns a message naming the valid size suffixes when an unsized mnemonic
 * lacks a register operand and matches multiple sizes, or NULL.
 */
static const char *
i386_ambiguous_size_message(
	const struct i386_asm_inst *inst,
	const char *base)
{
	const struct i386_sized_instruction *sized;
	char letter;
	int has_b;
	int has_w;
	int has_l;

	sized = i386_sized_lookup(base);
	if (sized == NULL)
		return NULL;

	letter = i386_size_letter(sized, inst);
	if (letter != '\0')
		return NULL;

	has_b = i386_find_suffixed_form(inst, base, 'b') != NULL;
	has_w = i386_find_suffixed_form(inst, base, 'w') != NULL;
	has_l = i386_find_suffixed_form(inst, base, 'l') != NULL;

	if (has_b && has_w && has_l) {
		sprintf(i386_ambiguous_message, "ambiguous operand size: write '%sb', '%sw' or '%sl'", base, base, base);
		return i386_ambiguous_message;
	}
	if (has_w && has_l) {
		sprintf(i386_ambiguous_message, "ambiguous operand size: write '%sw' or '%sl'", base, base);
		return i386_ambiguous_message;
	}
	if (has_b && has_w) {
		sprintf(i386_ambiguous_message, "ambiguous operand size: write '%sb' or '%sw'", base, base);
		return i386_ambiguous_message;
	}
	if (has_b && has_l) {
		sprintf(i386_ambiguous_message, "ambiguous operand size: write '%sb' or '%sl'", base, base);
		return i386_ambiguous_message;
	}

	return NULL;
}

/*
 * Finds the first form of a mnemonic whose operands match.
 */
static const struct i386_form *
i386_find_form(
	const struct i386_asm_inst *inst,
	const char *mnemonic)
{
	const struct i386_form *form;
	const struct i386_sized_instruction *sized;
	char letter;
	int different;
	int matched;

	/* Tries the forms in table order and takes the first that accepts the operands. */
	for (form = i386_forms;
	     form->mnemonic != NULL;
	     form++) {
		different = strcmp(form->mnemonic, mnemonic);
		if (different != 0)
			continue;
		matched = i386_form_matches(form, inst);
		if (matched)
			return form;
	}

	/* When an unsized mnemonic has a size-inferring rule, tries the suffixed mnemonic. */
	sized = i386_sized_lookup(mnemonic);
	if (sized != NULL) {
		letter = i386_size_letter(sized, inst);
		if (letter != '\0')
			return i386_find_suffixed_form(inst, mnemonic, letter);
	}

	/* No form of the mnemonic takes these operands. */
	return NULL;
}

/*
 * Tells whether a parsed operand fits a form's operand position.
 *
 * relax_short says that an expression that may end up as a constant of a signed byte is written as one.
 */
static int
i386_operand_matches(
	const struct i386_asm_operand *operand,
	unsigned form_operand,
	int relax_short)
{
	int is_general;
	int is_memory;
	int fits;

	/* Classifies the operand: a general register, or memory (a bare address counts as memory here). */
	is_general = 0;
	if (operand->kind == I386_OPD_REG)
		is_general = i386_is_gpr(operand->reg);
	is_memory = i386_is_memory(operand);

	/* Compares by the kind of operand the form wants. */
	switch (form_operand) {
	case I386F_R8:
		if (!is_general)
			return 0;
		if (operand->size != 1)
			return 0;
		if (operand->reg > I386_EBX)
			return 0;
		return 1;

	case I386F_R16:
		if (!is_general)
			return 0;
		if (operand->size != 2)
			return 0;
		return 1;

	case I386F_R32:
		if (!is_general)
			return 0;
		if (operand->size != 4)
			return 0;
		return 1;

	case I386F_RM8:
		if (is_memory)
			return 1;
		if (!is_general)
			return 0;
		if (operand->size != 1)
			return 0;
		if (operand->reg > I386_EBX)
			return 0;
		return 1;

	case I386F_RM16:
		if (is_memory)
			return 1;
		if (!is_general)
			return 0;
		if (operand->size != 2)
			return 0;
		return 1;

	case I386F_RM32:
	case I386F_IRM32:
		if (is_memory)
			return 1;
		if (!is_general)
			return 0;
		if (operand->size != 4)
			return 0;
		return 1;

	case I386F_IR16:
		if (!is_general)
			return 0;
		if (operand->size != 2)
			return 0;
		return 1;

	case I386F_IRM16:
		if (is_memory)
			return 1;
		if (!is_general)
			return 0;
		if (operand->size != 2)
			return 0;
		return 1;

	case I386F_M:
	case I386F_IM:
		if (is_memory)
			return 1;
		return 0;

	case I386F_IMM8S16:
	case I386F_IMM8S32:
	case I386F_IMM8U:
	case I386F_IMM16:
	case I386F_IMM32:
	case I386F_IMM16C:
	case I386F_IMM32C:
	case I386F_ONE:
	case I386F_THREE:
	case I386F_FARSEL:
		if (operand->kind != I386_OPD_IMM)
			return 0;
		fits = i386_immediate_fits(&operand->expr, form_operand, relax_short);
		return fits;

	case I386F_IMMV:
		if (operand->kind == I386_OPD_IMM)
			return 1;
		return 0;

	case I386F_MOFFS:
		if (operand->kind == I386_OPD_TARGET)
			return 1;
		if (operand->kind == I386_OPD_MEM && operand->base == CG_REG_NONE && operand->index == CG_REG_NONE)
			return 1;
		return 0;

	case I386F_REL32:
		if (operand->kind == I386_OPD_TARGET)
			return 1;
		return 0;

	case I386F_REL8:
		if (!relax_short)
			return 0;
		if (operand->kind != I386_OPD_TARGET)
			return 0;
		if (operand->expr.modifier != 0)
			return 0;
		return 1;

	case I386F_REL8F:
		if (operand->kind != I386_OPD_TARGET)
			return 0;
		if (operand->expr.modifier != 0)
			return 0;
		return 1;

	case I386F_CL:
		if (!is_general)
			return 0;
		if (operand->size != 1)
			return 0;
		if (operand->high_byte)
			return 0;
		if (operand->reg != I386_ECX)
			return 0;
		return 1;

	case I386F_AL:
		if (!is_general)
			return 0;
		if (operand->size != 1)
			return 0;
		if (operand->high_byte)
			return 0;
		if (operand->reg != I386_EAX)
			return 0;
		return 1;

	case I386F_AX:
		if (!is_general)
			return 0;
		if (operand->size != 2)
			return 0;
		if (operand->reg != I386_EAX)
			return 0;
		return 1;

	case I386F_EAX:
		if (!is_general)
			return 0;
		if (operand->size != 4)
			return 0;
		if (operand->reg != I386_EAX)
			return 0;
		return 1;

	case I386F_DX:
		return i386_is_port(operand);

	case I386F_SREG:
		if (operand->kind == I386_OPD_SREG)
			return 1;
		return 0;

	case I386F_ES:
	case I386F_CS:
	case I386F_SS:
	case I386F_DS:
	case I386F_FS:
	case I386F_GS:
		if (operand->kind != I386_OPD_SREG)
			return 0;
		if (operand->reg != form_operand - I386F_ES)
			return 0;
		return 1;

	case I386F_CREG:
		if (operand->kind == I386_OPD_CREG)
			return 1;
		return 0;

	case I386F_ST0:
		if (operand->kind != I386_OPD_ST)
			return 0;
		if (operand->st_index != 0)
			return 0;
		return 1;

	case I386F_STI:
		if (operand->kind != I386_OPD_ST)
			return 0;
		return 1;

	default:
		break;
	}

	/* No other kind of form operand matches anything. */
	return 0;
}

/*
 * Tells whether an immediate fits a form's immediate width.
 *
 * A constant is judged by its range; a symbol fits the 16-bit and the 32-bit widths, the ones a relocation exists for
 * in the encoder's forms, and the unsigned byte and the selector of a far pointer, whose fixup must fold to a number
 * by the end of the assembly.  The forms of a signed byte take a constant that fits it, and an expression that is no
 * constant yet when relax_short says it may end as one.  The forms for the accumulator take only constants that are
 * not symbols and not distances of labels, because a symbol is written in the form of the wide immediate.
 */
static int
i386_immediate_fits(
	const struct as_expr *expr,
	unsigned form_operand,
	int relax_short)
{
	int64_t minimum;
	int64_t maximum;
	int symbolic;
	int strict;

	symbolic = i386_is_symbolic(expr);
	strict = i386_is_strict_constant(expr);

	/* An expression that is not a constant yet fits the signed byte only as a trial, and without a modifier. */
	if (form_operand == I386F_IMM8S16 || form_operand == I386F_IMM8S32) {
		if (!strict) {
			if (!relax_short)
				return 0;
			if (expr->modifier != 0)
				return 0;
			return 1;
		}
		if (expr->value >= -128 && expr->value <= 127)
			return 1;
		if (form_operand == I386F_IMM8S16)
			return expr->value >= 0xFF80 && expr->value <= 0xFFFF;
		return expr->value >= 4294967168 && expr->value <= 4294967295;
	}

	/*
	 * The selector of a far pointer has the same length whatever its value: a distance of labels is taken as it is
	 * now, and an expression that still holds a symbol is a field that must fold to a number by the end of the
	 * assembly.
	 */
	if (form_operand == I386F_FARSEL) {
		if (symbolic)
			return 1;
		return expr->value >= 0 && expr->value <= 65535;
	}

	/* The forms for constants alone take nothing that a relocation or the layout decides. */
	if (form_operand == I386F_IMM16C || form_operand == I386F_IMM32C || form_operand == I386F_ONE || form_operand == I386F_THREE) {
		if (!strict)
			return 0;
		if (form_operand == I386F_ONE)
			return expr->value == 1;
		if (form_operand == I386F_THREE)
			return expr->value == 3;
	}

	/*
	 * A value known only later needs a field that a fixup finishes: the 16-bit and the 32-bit fields take a
	 * relocation, and the 8-bit field one that must fold to a number by the end of the assembly.
	 */
	if (symbolic) {
		if (form_operand == I386F_IMM32 || form_operand == I386F_IMM16 || form_operand == I386F_IMM8U)
			return 1;
		return 0;
	}

	/* Judges a constant by the range of the field. */
	switch (form_operand) {
	case I386F_IMM8U:
		minimum = -128;
		maximum = 255;
		break;

	case I386F_IMM16:
	case I386F_IMM16C:
		minimum = -32768;
		maximum = 65535;
		break;

	case I386F_IMM32:
	case I386F_IMM32C:
		minimum = -2147483647 - 1;
		maximum = 4294967295;
		break;

	default:
		/* Any other kind of operand has no immediate width. */
		return 0;
	}

	/* The constant fits when it lies within the range of the field. */
	if (expr->value < minimum)
		return 0;
	if (expr->value > maximum)
		return 0;

	/* Succeeded: the constant fits. */
	return 1;
}

/*
 * Returns the hardware number of a register operand: the number the ModRM and +r fields hold.
 */
static unsigned
i386_hw_number(
	const struct i386_asm_operand *operand)
{
	unsigned number;
	int is_general;

	/* The parser and the matching never let any other register reach the encoder. */
	is_general = i386_is_gpr(operand->reg);
	if (operand->kind != I386_OPD_REG || !is_general)
		zc_internal_error(__FILE__, __LINE__, "register without a hardware number");

	/* A general register's number is its place among the general registers. */
	number = operand->reg - I386_EAX;

	/* The high byte registers ah, ch, dh and bh are numbers 4 to 7 of the byte registers. */
	if (operand->size == 1 && operand->high_byte)
		number += 4;

	/* Succeeded: the number is the one the instruction holds. */
	return number;
}

/*
 * Returns the number the reg field of the ModRM byte holds for an operand: a general register's hardware number, the
 * number of a segment register, or the number of a control register.
 */
static unsigned
i386_register_field(
	const struct i386_asm_operand *operand)
{
	/* A segment register and a control register are numbered by the parser. */
	if (operand->kind == I386_OPD_SREG || operand->kind == I386_OPD_CREG)
		return (unsigned)operand->reg;

	/* Any other is a general register. */
	return i386_hw_number(operand);
}

/*
 * Writes the ModRM, SIB and displacement of a register or memory operand.
 *
 * An address without registers has the size default_bits: the size of the mode, or the one addr16 or addr32 sets.
 * Returns 0, or a negative I386_ERR_* code.
 *
 * Values referenced: [SDM2] Vol.2 2.1.5, Table 2-2 (the 32-bit ModRM forms) and Table 2-3
 * (the SIB forms): mod 00 with rm 101 is a bare disp32, rm 100 announces a SIB byte, and a SIB base
 * of 101 with mod 00 is no base and a disp32.
 */
static int
i386_emit_modrm(
	struct i386_encoded *out,
	unsigned reg_field,
	const struct i386_asm_operand *rm,
	unsigned default_bits)
{
	const struct as_expr *expr;
	uint64_t displacement;
	uint32_t type;
	cg_reg base;
	cg_reg index;
	unsigned mod;
	unsigned rm_field;
	unsigned scale_bits;
	unsigned base_low;
	unsigned index_low;
	unsigned address_bits;
	int needs_sib;
	int symbolic;
	int base_is_general;
	int index_is_general;
	int status;

	/* A register operand is the whole encoding: mod 11 and the register number. */
	if (rm->kind == I386_OPD_REG) {
		i386_put_bytes(out, 0xC0U | (reg_field << 3) | i386_hw_number(rm), 1);
		return 0;
	}

	/* A bare address (kind TARGET) is an absolute memory operand with no registers. */
	base = rm->base;
	index = rm->index;
	if (rm->kind == I386_OPD_TARGET) {
		base = CG_REG_NONE;
		index = CG_REG_NONE;
	}

	/* An address of 16 bits has its own forms: registers of 16 bits, or none in 16-bit code. */
	address_bits = rm->addr_bits;
	if (address_bits == 0)
		address_bits = default_bits;
	if (address_bits == 16)
		return i386_emit_modrm16(out, reg_field, rm);

	/* The base and the index are 32-bit general registers; the index is not esp. */
	base_is_general = i386_is_gpr(base);
	index_is_general = i386_is_gpr(index);
	if (base != CG_REG_NONE && !base_is_general)
		return I386_ERR_MEMORY;
	if (index != CG_REG_NONE && !index_is_general)
		return I386_ERR_MEMORY;
	if (index == I386_ESP)
		return I386_ERR_MEMORY;

	/* Takes the scale field of the SIB byte from the scale written. */
	scale_bits = 0;
	if (index != CG_REG_NONE) {
		if (rm->scale == 1) {
			scale_bits = 0;
		} else if (rm->scale == 2) {
			scale_bits = 1;
		} else if (rm->scale == 4) {
			scale_bits = 2;
		} else if (rm->scale == 8) {
			scale_bits = 3;
		} else {
			return I386_ERR_MEMORY;
		}
	}

	/*
	 * A displacement that holds a symbol is left to a relocation; any other is a number of 32 bits.
	 * An address wraps at 2^32, so 0xffffffff is -1 and takes the 8-bit form.
	 */
	expr = &rm->expr;
	symbolic = i386_is_symbolic(expr);
	type = 0;
	displacement = 0;
	if (symbolic) {
		status = i386_displacement_type(expr, &type);
		if (status != 0)
			return status;
	} else if (expr->value < -2147483647 - 1 || expr->value > 4294967295) {
		return I386_ERR_DISPLACEMENT;
	} else {
		displacement = (uint64_t)expr->value & 0xFFFFFFFFU;
	}

	/* No base and no index: mod 00, rm 101 and a 32-bit absolute address. */
	if (base == CG_REG_NONE && index == CG_REG_NONE) {
		i386_put_bytes(out, ((reg_field << 3) | 5), 1);
		if (symbolic) {
			i386_add_fixup(out, out->length, 4, 0, type, expr);
			i386_put_bytes(out, 0, 4);
		} else {
			i386_put_bytes(out, displacement, 4);
		}
		return 0;
	}

	/* No base register: mod 00, rm 100, a SIB byte whose base is 101 (none) and a 32-bit displacement. */
	if (base == CG_REG_NONE) {
		index_low = index - I386_EAX;
		i386_put_bytes(out, ((reg_field << 3) | 4), 1);
		i386_put_bytes(out, (scale_bits << 6) | (index_low << 3) | 5, 1);
		if (symbolic) {
			i386_add_fixup(out, out->length, 4, 0, type, expr);
			i386_put_bytes(out, 0, 4);
		} else {
			i386_put_bytes(out, displacement, 4);
		}
		return 0;
	}

	/* A base register: the displacement is omitted for 0, 8 bits for -128 to 127, otherwise 32 bits; a distance of labels is always 32 bits. */
	base_low = base - I386_EAX;
	mod = 2;
	if (symbolic || expr->layout_constant) {
		mod = 2;
	} else if (displacement == 0 && base_low != 5) {
		mod = 0;
	} else if (displacement <= 127 || displacement >= 0xFFFFFF80U) {
		mod = 1;
	}

	/* An index, or a base of esp, is written through a SIB byte, and rm 100 announces it. */
	needs_sib = 0;
	if (index != CG_REG_NONE)
		needs_sib = 1;
	if (base_low == 4)
		needs_sib = 1;
	rm_field = base_low;
	if (needs_sib)
		rm_field = 4;
	i386_put_bytes(out, (mod << 6) | (reg_field << 3) | rm_field, 1);

	/* The SIB byte: the index field 100 means no index. */
	if (needs_sib) {
		index_low = 4;
		if (index != CG_REG_NONE)
			index_low = index - I386_EAX;
		i386_put_bytes(out, (scale_bits << 6) | (index_low << 3) | base_low, 1);
	}

	/* Writes the displacement. */
	if (mod == 1) {
		i386_put_bytes(out, displacement, 1);
	} else if (mod == 2) {
		if (symbolic) {
			i386_add_fixup(out, out->length, 4, 0, type, expr);
			i386_put_bytes(out, 0, 4);
		} else {
			i386_put_bytes(out, displacement, 4);
		}
	}

	/* Succeeded: the operand is encoded. */
	return 0;
}

/*
 * Writes the ModRM byte and displacement of a memory operand with a 16-bit address.
 *
 * The registers are bx or bp as the base and si or di as the index, with the scale 1; a displacement of 0 is left
 * out (but not with bp as the only register, which has no such form), one that is written as -128 to 127 takes 8
 * bits, and any other 16 bits.  An address with a symbol or a distance of labels always takes 16 bits.  An address
 * without registers is the absolute address of mod 00 and rm 110.  Returns 0, or a negative I386_ERR_* code.
 *
 * Values referenced: [SDM2] Vol.2 2.1.5, Table 2-1 (the 16-bit ModRM forms): rm 000 to 111 are bx+si, bx+di, bp+si,
 * bp+di, si, di, bp (or the bare disp16 with mod 00) and bx.
 */
static int
i386_emit_modrm16(
	struct i386_encoded *out,
	unsigned reg_field,
	const struct i386_asm_operand *rm)
{
	const struct as_expr *expr;
	cg_reg base;
	cg_reg index;
	uint64_t displacement;
	uint32_t type;
	unsigned rm_field;
	unsigned mod;
	int symbolic;

	/* A bare address (kind TARGET) has no registers. */
	base = rm->base;
	index = rm->index;
	if (rm->kind == I386_OPD_TARGET) {
		base = CG_REG_NONE;
		index = CG_REG_NONE;
	}

	/* The scale of a 16-bit address is always 1. */
	if (index != CG_REG_NONE && rm->scale != 1)
		return I386_ERR_ADDRESS16;

	/* Takes the displacement: a symbol is left to a relocation of 16 bits, a number must fit 16 bits. */
	expr = &rm->expr;
	symbolic = i386_is_symbolic(expr);
	type = 0;
	displacement = 0;
	if (symbolic) {
		if (expr->modifier != 0)
			return I386_ERR_MODIFIER;
		type = ZC_R_386_16;
	} else if (expr->value < -32768 || expr->value > 65535) {
		return I386_ERR_DISPLACEMENT16;
	} else {
		displacement = (uint64_t)expr->value & 0xFFFFU;
	}

	/* No register: mod 00, rm 110 and the absolute address of 16 bits. */
	if (base == CG_REG_NONE && index == CG_REG_NONE) {
		i386_put_bytes(out, ((reg_field << 3) | 6), 1);
		if (symbolic) {
			i386_add_fixup(out, out->length, 2, 0, type, expr);
			i386_put_bytes(out, 0, 2);
		} else {
			i386_put_bytes(out, displacement, 2);
		}
		return 0;
	}

	/* Finds the rm field of the registers written: a base alone is si, di, bp or bx, a pair is bx or bp with si or di. */
	rm_field = 8;
	if (index == CG_REG_NONE) {
		if (base == I386_ESI)
			rm_field = 4;
		else if (base == I386_EDI)
			rm_field = 5;
		else if (base == I386_EBP)
			rm_field = 6;
		else if (base == I386_EBX)
			rm_field = 7;
	} else if (base == I386_EBX || base == I386_EBP) {
		if (index == I386_ESI)
			rm_field = (base == I386_EBX) ? 0U : 2U;
		else if (index == I386_EDI)
			rm_field = (base == I386_EBX) ? 1U : 3U;
	}
	if (rm_field == 8)
		return I386_ERR_ADDRESS16;

	/* Chooses the size of the displacement from what was written. */
	mod = 2;
	if (symbolic || expr->layout_constant) {
		mod = 2;
	} else if (expr->value == 0 && rm_field != 6) {
		mod = 0;
	} else if (expr->value >= -128 && expr->value <= 127) {
		mod = 1;
	}

	/* Writes the ModRM byte and the displacement. */
	i386_put_bytes(out, (mod << 6) | (reg_field << 3) | rm_field, 1);
	if (mod == 1) {
		i386_put_bytes(out, displacement, 1);
	} else if (mod == 2) {
		if (symbolic) {
			i386_add_fixup(out, out->length, 2, 0, type, expr);
			i386_put_bytes(out, 0, 2);
		} else {
			i386_put_bytes(out, displacement, 2);
		}
	}

	/* Succeeded: the operand is encoded. */
	return 0;
}

/*
 * Appends a little-endian value of size bytes to an encoded instruction.
 */
static void
i386_put_bytes(
	struct i386_encoded *out,
	uint64_t value,
	unsigned size)
{
	unsigned index;

	/* No instruction of the table is longer than the architecture's 15 bytes. */
	if (out->length + size > I386_MAX_INSTRUCTION)
		zc_internal_error(__FILE__, __LINE__, "instruction longer than 15 bytes");

	/* Writes the least significant byte first. */
	for (index = 0;
	     index < size;
	     index++) {
		out->bytes[out->length] = (unsigned char)(value & 0xFF);
		out->length++;
		value >>= 8;
	}
}

/*
 * Splits a written mnemonic into its base and a condition code.
 *
 * Returns 0 for an ordinary mnemonic (copied to base unchanged), 1 for a
 * conditional jump, set or move (base becomes "j<cc>", "set<cc>",
 * "cmov<cc>", "cmov<cc>w" or "cmov<cc>l" and *condition the tttn code), or
 * -1 for a mnemonic that is too long or a condition that does not exist.
 */
static int
i386_resolve_mnemonic(
	const char *written,
	char *base,
	unsigned *condition)
{
	static const char *const plain_jumps[] = { "jmp", "jmpw", "jmpl", "jcxz", "jecxz", NULL };
	char name[I386_MNEMONIC_SIZE];
	size_t length;
	int found;
	int different;
	unsigned plain_index;
	int is_plain;

	/* Refuses a name that would not fit the buffer. */
	length = strlen(written);
	if (length >= I386_MNEMONIC_SIZE)
		return -1;

	/* A conditional jump is j followed by a condition name; jmp, jmpw, jmpl, jcxz and jecxz are not one. */
	is_plain = 0;
	for (plain_index = 0;
	     plain_jumps[plain_index] != NULL;
	     plain_index++) {
		different = strcmp(written, plain_jumps[plain_index]);
		if (different == 0)
			is_plain = 1;
	}
	if (written[0] == 'j' && !is_plain) {
		found = i386_condition_lookup(written + 1, condition);
		if (!found)
			return -1;
		strcpy(base, "j<cc>");
		return 1;
	}

	/* A conditional set is set followed by a condition name. */
	different = strncmp(written, "set", 3);
	if (different == 0) {
		found = i386_condition_lookup(written + 3, condition);
		if (!found)
			return -1;
		strcpy(base, "set<cc>");
		return 1;
	}

	/*
	 * A conditional move is cmov, a condition name and optionally the size letter w or l.  The whole
	 * rest is tried first: cmovl and cmovnl are the conditions l and nl without a size.
	 */
	different = strncmp(written, "cmov", 4);
	if (different == 0) {
		found = i386_condition_lookup(written + 4, condition);
		if (found) {
			strcpy(base, "cmov<cc>");
			return 1;
		}

		if (length <= 5 || (written[length - 1] != 'w' && written[length - 1] != 'l'))
			return -1;

		memcpy(name, written + 4, length - 5);
		name[length - 5] = '\0';
		found = i386_condition_lookup(name, condition);
		if (!found)
			return -1;

		if (written[length - 1] == 'w')
			strcpy(base, "cmov<cc>w");
		else
			strcpy(base, "cmov<cc>l");

		return 1;
	}

	/* Any other mnemonic is used as written. */
	strcpy(base, written);
	*condition = 0;
	return 0;
}

/*
 * Tells whether a register id is a general register.
 */
static int
i386_is_gpr(
	cg_reg reg)
{
	/* The general registers are numbered from eax to edi. */
	if (reg >= I386_EAX && reg <= I386_EDI)
		return 1;

	/* Anything else is not one. */
	return 0;
}

/*
 * Tells whether an operand is memory: written with parentheses or a segment, or a bare address.
 */
static int
i386_is_memory(
	const struct i386_asm_operand *operand)
{
	/* A memory operand with a base, an index or a segment. */
	if (operand->kind == I386_OPD_MEM)
		return 1;

	/* A bare address reads as an absolute memory operand when the instruction takes memory. */
	if (operand->kind == I386_OPD_TARGET)
		return 1;

	/* Registers and immediates are not memory. */
	return 0;
}

/*
 * Tells whether an expression still holds a symbol, so that its value is left to a relocation.
 */
static int
i386_is_symbolic(
	const struct as_expr *expr)
{
	/* A constant holds no symbol whatever its other fields say. */
	if (expr->is_constant)
		return 0;

	/* A symbol, or the symbol subtracted in a difference, leaves the value open. */
	if (expr->symbol != 0)
		return 1;
	if (expr->minus_symbol != 0)
		return 1;

	/* No symbol: the value alone is the expression. */
	return 0;
}

/*
 * Tells whether an expression is a number that nothing later can change: no symbol, and no distance of labels,
 * whose value depends on how long the instructions before it are made.
 */
static int
i386_is_strict_constant(
	const struct as_expr *expr)
{
	/* A symbol leaves the value to the linker. */
	if (i386_is_symbolic(expr))
		return 0;

	/* A distance of labels is a number only in the layout of the pass that read it. */
	if (expr->layout_constant)
		return 0;

	/* The value alone is the expression. */
	return 1;
}

/*
 * Returns the immediate of an instruction whose length the layout decides, or NULL when there is none.
 *
 * It is an expression that may end up a constant of a signed byte: written as a constant would be, the instruction
 * takes the short form with the sign-extended byte; the assembler tells whether it does with the relax request.
 */
static const struct as_expr *
i386_relax_candidate(
	const struct i386_asm_inst *inst)
{
	struct i386_asm_inst probe;
	char base[I386_MNEMONIC_SIZE];
	const struct i386_form *form;
	const struct as_expr *expr;
	unsigned condition;
	unsigned operand_index;
	unsigned form_operand;
	int found;
	int resolved;

	/* Looks for an immediate that is not a number yet and has no modifier. */
	found = 0;
	for (operand_index = 0;
	     operand_index < inst->operand_count;
	     operand_index++) {
		if (inst->op[operand_index].kind != I386_OPD_IMM)
			continue;
		if (i386_is_strict_constant(&inst->op[operand_index].expr))
			continue;
		if (inst->op[operand_index].expr.modifier != 0)
			continue;
		found = 1;
	}
	if (!found)
		return NULL;

	/* The form the instruction would take if the short form was chosen. */
	probe = *inst;
	probe.relax_short = 1;
	resolved = i386_resolve_mnemonic(inst->mnemonic, base, &condition);
	if (resolved < 0)
		return NULL;
	form = i386_find_form(&probe, base);
	if (form == NULL || form->imm_operand < 0)
		return NULL;

	/* Only the forms of the signed byte can be told to take the wide form. */
	form_operand = form->operands[form->imm_operand];
	if (form_operand != I386F_IMM8S16 && form_operand != I386F_IMM8S32)
		return NULL;
	expr = &inst->op[form->imm_operand].expr;
	if (i386_is_strict_constant(expr))
		return NULL;
	return expr;
}

/*
 * Tells whether the jump on the count register is the one of the size of the addresses: jcxz with 16-bit
 * addresses, jecxz with 32-bit ones (addr16 or addr32 changes the size); any other form is of no concern here.
 */
static int
i386_count_jump_fits(
	const struct i386_form *form,
	unsigned address_bits)
{
	int different;

	/* jcxz is for 16-bit addresses. */
	different = strcmp(form->mnemonic, "jcxz");
	if (different == 0 && address_bits != 16)
		return 0;

	/* jecxz is for 32-bit addresses. */
	different = strcmp(form->mnemonic, "jecxz");
	if (different == 0 && address_bits != 32)
		return 0;

	/* Any other form fits every size. */
	return 1;
}

/*
 * Tells whether an instruction is a move to the segment register CS (8E /1).
 *
 * Values referenced: [SDM2] Vol.2 MOV instruction page, Opcode table (8E /r) and the Protected Mode Exceptions
 * (#UD if attempting to load the CS register).
 */
static int
i386_moves_to_code_segment(
	const struct i386_form *form,
	const struct i386_asm_inst *inst)
{
	const struct i386_asm_operand *operand;

	/* Only the form with the opcode 8E and a segment register in the reg field is a move to a segment register. */
	if (form->opcode_length != 1 || form->opcode[0] != 0x8E)
		return 0;
	if (form->reg_operand < 0)
		return 0;
	operand = &inst->op[form->reg_operand];
	if (operand->kind != I386_OPD_SREG)
		return 0;

	/* The code segment register is number 1. */
	if (operand->reg == 1)
		return 1;
	return 0;
}

/*
 * Tells whether a form is a string instruction: one of movs, cmps, stos, lods, scas, ins and outs, whose memory
 * operands are implied (and are addressed with esi and edi when the address size is 32 bits).
 *
 * Values referenced: [SDM2] Vol.2 MOVS, CMPS, SCAS, LODS, STOS, INS and OUTS instruction pages, Opcode tables (A4 to A7,
 * AA to AF, 6C to 6F).
 */
static int
i386_is_string_form(
	const struct i386_form *form)
{
	unsigned char opcode;

	/* A string instruction has no operand written, and a one-byte opcode. */
	if (form->operand_count != 0 || form->opcode_length != 1)
		return 0;
	opcode = form->opcode[0];
	if (opcode >= 0xA4 && opcode <= 0xA7)
		return 1;
	if (opcode >= 0xAA && opcode <= 0xAF)
		return 1;
	if (opcode >= 0x6C && opcode <= 0x6F)
		return 1;

	/* No other instruction without operands has such an opcode. */
	return 0;
}

/*
 * Tells whether an instruction may carry a repeat prefix: a string instruction, a near return, or nop, which the
 * prefix makes pause.
 *
 * Values referenced: [SDM2] Vol.2 REP/REPE/REPZ/REPNE/REPNZ, RET (C3, C2 iw) and PAUSE (F3 90) instruction pages.
 */
static int
i386_repeat_allowed(
	const struct i386_form *form)
{
	int is_string;

	/* The string instructions, which the prefix repeats. */
	is_string = i386_is_string_form(form);
	if (is_string)
		return 1;

	/* The near returns, where it only lengthens the instruction, and nop, which is the 90 that exchanges no operands. */
	if (form->opcode[0] == 0xC3 || form->opcode[0] == 0xC2 || (form->opcode[0] == 0x90 && form->operand_count == 0))
		return 1;

	/* No other instruction of the table takes one; the prefixes of HLE and MPX are not supported. */
	return 0;
}

/*
 * Takes away the operands written with a string instruction, which are the registers it always uses.
 *
 * They must be those registers, with addresses of one size.  The operands
 * choose three things: the override of the source goes to *segment, the size
 * of the addresses to *address_bits, and the accumulator gives the size letter
 * when the mnemonic has none.  *base becomes the mnemonic with its letter, and
 * the instruction is left without operands.  Another instruction is left as it
 * is.  Returns 0, or -1 with *message set.
 *
 * Values referenced: [SDM2] Vol.2 MOVS, CMPS, LODS, STOS, SCAS, INS and OUTS instruction pages (the registers of the
 * operands; the segment of the source may be overridden and that of the destination may not).
 */
static int
i386_imply_string_operands(
	struct i386_asm_inst *inst,
	char *base,
	unsigned *segment,
	unsigned *address_bits,
	const char **message)
{
	const struct i386_string_instruction *string;
	const struct i386_asm_operand *operand;
	unsigned first_role;
	unsigned role;
	unsigned index;
	char letter;
	char accumulator_letter;

	/* Only a string instruction with operands has anything to take away. */
	if (inst->operand_count == 0)
		return 0;
	string = i386_string_lookup(base, &letter);
	if (string == NULL)
		return 0;

	/* One operand is the memory of an instruction whose other operand is the accumulator. */
	first_role = 0;
	if (inst->operand_count == 1) {
		if (string->roles[0] == I386_STRING_ACCUMULATOR) {
			first_role = 1;
		} else if (string->roles[1] != I386_STRING_ACCUMULATOR) {
			*message = "operand combination not supported";
			return -1;
		}
	} else if (inst->operand_count != 2) {
		*message = "too many operands";
		return -1;
	}

	/* Each operand must be what the instruction uses in its place; notes what the operands choose. */
	accumulator_letter = '\0';
	for (index = 0;
	     index < inst->operand_count;
	     index++) {
		operand = &inst->op[index];
		role = string->roles[first_role + index];
		*message = i386_check_string_operand(operand, role);
		if (*message != NULL)
			return -1;

		/* The accumulator tells the size of the operation, and the port nothing. */
		if (role == I386_STRING_ACCUMULATOR) {
			accumulator_letter = 'b';
			if (operand->size == 2)
				accumulator_letter = 'w';
			else if (operand->size == 4)
				accumulator_letter = 'l';
			continue;
		}
		if (role == I386_STRING_PORT)
			continue;

		/* One prefix gives the size of both addresses. */
		if (*address_bits != 0 && operand->addr_bits != *address_bits) {
			*message = "the memory operands of a string instruction must have addresses of one size";
			return -1;
		}
		*address_bits = operand->addr_bits;

		/* Remembers the override of the source; %ds is its segment without one. */
		if (role == I386_STRING_SOURCE && operand->segment != I386_SEGMENT_DS)
			*segment = operand->segment;
	}

	/* The accumulator must have the size of the letter, and stands for the letter when none is written. */
	if (letter != '\0' && accumulator_letter != '\0' && letter != accumulator_letter) {
		*message = "operand combination not supported";
		return -1;
	}
	if (letter == '\0' && accumulator_letter == '\0') {
		*message = "a string instruction needs a size letter when no accumulator is written";
		return -1;
	}

	/* Writes the mnemonic of the form: the name and the letter. */
	strcpy(base, string->name);
	index = (unsigned)strlen(base);
	base[index] = letter;
	if (letter == '\0')
		base[index] = accumulator_letter;
	base[index + 1] = '\0';

	/* Succeeded: no operand is left. */
	inst->operand_count = 0;
	return 0;
}

/*
 * Checks one operand of a string instruction against what it stands for: NULL, or the message.
 */
static const char *
i386_check_string_operand(
	const struct i386_asm_operand *operand,
	unsigned role)
{
	cg_reg base;
	int is_port;

	/* The accumulator, in any of its sizes; %ah is not one. */
	if (role == I386_STRING_ACCUMULATOR) {
		if (operand->kind != I386_OPD_REG || operand->indirect || operand->reg != I386_EAX || operand->high_byte)
			return "operand combination not supported";
		return NULL;
	}

	/* The port register. */
	if (role == I386_STRING_PORT) {
		is_port = i386_is_port(operand);
		if (!is_port || operand->indirect)
			return "operand combination not supported";
		return NULL;
	}

	/* The memory is what the register points to: nothing may be added to it. */
	base = I386_ESI;
	if (role == I386_STRING_DESTINATION)
		base = I386_EDI;
	if (operand->kind != I386_OPD_MEM ||
	    operand->indirect ||
	    operand->base != base ||
	    operand->index != CG_REG_NONE)
		return "a string instruction reads (%esi) or (%edi) and writes (%edi)";
	if (!operand->expr.is_constant || operand->expr.value != 0)
		return "the address of a string instruction cannot have a displacement";

	/* The destination is always in %es, whatever override the instruction has. */
	if (role == I386_STRING_DESTINATION && operand->segment != 0 && operand->segment != I386_SEGMENT_ES)
		return "the segment of the (%edi) operand of a string instruction is always %es";

	/* Succeeded: the operand is the one the instruction uses. */
	return NULL;
}

/*
 * Finds a string instruction by its name, alone or with a size letter: its row, or NULL.  *letter is the letter, or 0.
 */
static const struct i386_string_instruction *
i386_string_lookup(
	const char *mnemonic,
	char *letter)
{
	const struct i386_string_instruction *string;
	size_t stem;
	int different;

	/* The mnemonic is a name of the table, alone or followed by one size letter. */
	for (string = i386_string_instructions;
	     string->name != NULL;
	     string++) {
		stem = strlen(string->name);
		different = strncmp(mnemonic, string->name, stem);
		if (different != 0)
			continue;

		/* The name alone. */
		*letter = mnemonic[stem];
		if (*letter == '\0')
			return string;

		/* A longer rest, or a letter that is no size, makes another mnemonic (movsbl). */
		if (mnemonic[stem + 1] != '\0')
			continue;
		if (*letter == 'b' || *letter == 'w' || *letter == 'l')
			return string;
	}

	/* The mnemonic is no string instruction. */
	*letter = '\0';
	return NULL;
}

/*
 * Tells whether an operand is the port register: %dx, or (%dx), which reads as an address with a base that no address has.
 */
static int
i386_is_port(
	const struct i386_asm_operand *operand)
{
	/* The 16-bit register itself. */
	if (operand->kind == I386_OPD_REG) {
		if (operand->reg == I386_EDX && operand->size == 2)
			return 1;
		return 0;
	}

	/* The register in parentheses, with nothing added to it. */
	if (operand->kind != I386_OPD_MEM || operand->addr_bits != 16)
		return 0;
	if (operand->base != I386_EDX || operand->index != CG_REG_NONE)
		return 0;
	if (operand->segment != 0)
		return 0;
	if (!operand->expr.is_constant || operand->expr.value != 0)
		return 0;

	/* Succeeded: the operand is the port. */
	return 1;
}

/*
 * Returns the target of a jump whose length the layout decides, or NULL when there is none.
 *
 * It is jmp or a conditional jump to an expression written without a star or a modifier, with no prefix word:
 * the short form is the opcode and a byte, and the assembler tells whether it reaches with the relax request.
 */
static const struct as_expr *
i386_branch_candidate(
	const struct i386_asm_inst *inst)
{
	char base[I386_MNEMONIC_SIZE];
	const struct i386_asm_operand *operand;
	unsigned condition;
	int different;
	int resolved;

	/* One operand that is a target, and no prefix word before the jump. */
	if (inst->operand_count != 1 || inst->rep != 0 || inst->lock)
		return NULL;
	operand = &inst->op[0];
	if (operand->kind != I386_OPD_TARGET || operand->indirect)
		return NULL;

	/* A relocation modifier asks for the near form. */
	if (operand->expr.modifier != 0)
		return NULL;

	/* Only jmp and the conditional jumps have both forms. */
	resolved = i386_resolve_mnemonic(inst->mnemonic, base, &condition);
	if (resolved < 0)
		return NULL;
	different = strcmp(base, "jmp");
	if (different == 0)
		return &operand->expr;
	different = strcmp(base, "j<cc>");
	if (different == 0)
		return &operand->expr;

	/* Any other instruction has one form. */
	return NULL;
}

/*
 * Tells whether the table has a form of this mnemonic at all.
 */
static int
i386_mnemonic_known(
	const char *mnemonic)
{
	const struct i386_form *form;
	const struct i386_sized_instruction *sized;
	int different;

	/* Looks for any form with the name. */
	for (form = i386_forms;
	     form->mnemonic != NULL;
	     form++) {
		different = strcmp(form->mnemonic, mnemonic);
		if (different == 0)
			return 1;
	}

	/* Also recognizes unsized mnemonics whose size is inferred from operands. */
	sized = i386_sized_lookup(mnemonic);
	if (sized != NULL)
		return 1;

	/* No form has this name. */
	return 0;
}

/* Looks up an unsized mnemonic in the size-inference table, or returns NULL. */
static const struct i386_sized_instruction *
i386_sized_lookup(
	const char *mnemonic)
{
	const struct i386_sized_instruction *sized;
	int different;

	/* Compares the whole name with each row. */
	for (sized = i386_sized_instructions;
	     sized->name != NULL;
	     sized++) {
		different = strcmp(sized->name, mnemonic);
		if (different == 0)
			return sized;
	}

	/* Not an unsized mnemonic. */
	return NULL;
}

/* Infers the AT&T size suffix ('b', 'w', 'l') from the operands of an unsized instruction, or '\0'. */
static char
i386_size_letter(
	const struct i386_sized_instruction *sized,
	const struct i386_asm_inst *inst)
{
	const struct i386_asm_operand *operand;
	unsigned first;
	unsigned limit;
	unsigned index;
	char letter;

	/* Selects which operands participate in size inference. */
	first = 0;
	limit = inst->operand_count;
	if (sized->rule == I386_SIZE_DESTINATION && limit > 0)
		first = limit - 1;
	if (sized->rule == I386_SIZE_IN || sized->rule == I386_SIZE_OUT) {
		if (limit != 2)
			return '\0';
		if (sized->rule == I386_SIZE_IN)
			first = 1;
		else
			limit = 1;
	}

	/* Initializes the default letter (mode-width 'm' becomes 'w' in 16-bit or 'l' in 32-bit). */
	letter = sized->unsized_letter;
	if (letter == 'm')
		letter = inst->code_bits == 16 ? 'w' : 'l';

	/* Examines the selected operands for general or segment registers. */
	for (index = first;
	     index < limit;
	     index++) {
		operand = &inst->op[index];
		if (operand->kind == I386_OPD_SREG) {
			if (letter == '\0')
				letter = 'w';
			continue;
		}
		if (operand->kind != I386_OPD_REG)
			continue;
		if (operand->size == 1)
			letter = 'b';
		else if (operand->size == 2)
			letter = 'w';
		else if (operand->size == 4)
			letter = 'l';
	}

	/* Returns the inferred size letter or '\0'. */
	return letter;
}

/*
 * Tells whether an instruction may carry the LOCK prefix.
 *
 * Values referenced: [SDM2] Vol.2 LOCK instruction page (ADD, ADC, AND, BTC,
 * BTR, BTS, CMPXCHG, CMPXCHG8B, CMPXCHG16B, DEC, INC, NEG, NOT, OR, SBB, SUB, XOR,
 * XADD and XCHG with a memory destination operand).  Of these the encoder has
 * add, adc, and, cmpxchg, cmpxchg8b, dec, inc, neg, not, or, sbb, sub, xor, xadd and xchg.
 */
static int
i386_lock_allowed(
	const struct i386_form *form,
	const struct i386_asm_inst *inst)
{
	static const char *const lockable[] = {
		"add", "adc", "sub", "sbb", "and", "or", "xor", "inc", "dec", "neg", "not",
		"xadd", "cmpxchg", "xchg", "bts", "btr", "btc", NULL
	};
	char name[16];
	size_t length;
	unsigned index;
	int different;
	int is_memory;

	/* cmpxchg8b has no size letter; every other mnemonic is a name and a size letter, and the name decides. */
	different = strcmp(form->mnemonic, "cmpxchg8b");
	if (different != 0) {
		length = strlen(form->mnemonic);
		if (length < 2 || length >= sizeof(name))
			return 0;
		memcpy(name, form->mnemonic, length - 1);
		name[length - 1] = '\0';

		/* Looks the name up among the instructions that can be locked. */
		for (index = 0;
		     lockable[index] != NULL;
		     index++) {
			different = strcmp(name, lockable[index]);
			if (different == 0)
				break;
		}
		if (lockable[index] == NULL)
			return 0;
	}

	/* The destination, the last operand, must be memory; xchg takes its memory operand on either side. */
	if (inst->operand_count == 0)
		return 0;
	is_memory = i386_is_memory(&inst->op[inst->operand_count - 1]);
	if (!is_memory && inst->operand_count == 2 && strncmp(form->mnemonic, "xchg", 4) == 0)
		is_memory = i386_is_memory(&inst->op[0]);
	if (!is_memory)
		return 0;

	/* Succeeded: the instruction can be locked. */
	return 1;
}

/*
 * Tells whether every operand of an instruction is accepted by a form of the right mnemonic.
 */
static int
i386_form_matches(
	const struct i386_form *form,
	const struct i386_asm_inst *inst)
{
	unsigned index;
	unsigned form_operand;
	int wants_indirect;
	int matched;

	/* The operand count must be the form's. */
	if (inst->operand_count != form->operand_count)
		return 0;

	/* Each operand must be of the kind the form wants in that place. */
	for (index = 0;
	     index < form->operand_count;
	     index++) {
		form_operand = form->operands[index];
		matched = i386_operand_matches(&inst->op[index], form_operand, inst->relax_short);
		if (!matched)
			return 0;

		/* A star is written exactly when the form is the indirect form of a branch. */
		wants_indirect = 0;
		if (form_operand == I386F_IRM32 || form_operand == I386F_IR16 || form_operand == I386F_IRM16 || form_operand == I386F_IM)
			wants_indirect = 1;
		if (inst->op[index].indirect != wants_indirect)
			return 0;
	}

	/* Succeeded: the form takes the operands. */
	return 1;
}

/*
 * Returns the number of bytes an immediate or rel32 operand occupies, 0 for any other operand.
 */
static unsigned
i386_immediate_size(
	unsigned form_operand)
{
	/* One byte for the 8-bit immediates. */
	if (form_operand == I386F_IMM8S16 || form_operand == I386F_IMM8S32 || form_operand == I386F_IMM8U)
		return 1;

	/* Two bytes for the 16-bit immediate. */
	if (form_operand == I386F_IMM16 || form_operand == I386F_IMM16C)
		return 2;

	/* One byte for the rel8 field. */
	if (form_operand == I386F_REL8 || form_operand == I386F_REL8F)
		return 1;

	/* Four bytes for the 32-bit immediate and the rel32 field. */
	if (form_operand == I386F_IMM32 || form_operand == I386F_IMM32C || form_operand == I386F_REL32)
		return 4;

	/* Not an immediate. */
	return 0;
}

/*
 * Records the field of an instruction that a symbol will fill.
 */
static void
i386_add_fixup(
	struct i386_encoded *out,
	unsigned offset,
	unsigned size,
	int pc_relative,
	uint32_t type,
	const struct as_expr *expr)
{
	struct i386_enc_fixup *fixup;

	/* An instruction of the table has at most a displacement and an immediate that hold symbols. */
	if (out->fixup_count >= 2)
		zc_internal_error(__FILE__, __LINE__, "more than two fixups in one instruction");

	/* Fills the next fixup; the distance to the end of the instruction is known when the whole is built. */
	fixup = &out->fixups[out->fixup_count];
	out->fixup_count++;
	fixup->offset = offset;
	fixup->size = size;
	fixup->pc_relative = pc_relative;
	fixup->reloc_type = type;
	fixup->expr = *expr;
	fixup->pc_bias = 0;
	fixup->flags = 0;
}

/*
 * Chooses the relocation type of a displacement that holds a symbol: 0, or a negative I386_ERR_* code.
 *
 * Values referenced: [I386ABI] 3.3.1 Table 3.6 (32, GOT32, GOTOFF), and [TLS] 4.2 and 4.4 (the
 * @gotntpoff, @indntpoff, @tlsgd, @ntpoff and @dtpoff expressions create TLS_GOTIE, TLS_IE, TLS_GD, TLS_LE and
 * TLS_LDO_32).
 */
static int
i386_displacement_type(
	const struct as_expr *expr,
	uint32_t *type)
{
	/* The relocation follows the modifier written after the symbol. */
	switch (expr->modifier) {
	case 0:
		*type = ZC_R_386_32;
		return 0;

	case I386_MOD_GOT:
		*type = ZC_R_386_GOT32;
		return 0;

	case I386_MOD_GOTOFF:
		*type = ZC_R_386_GOTOFF;
		return 0;

	case I386_MOD_NTPOFF:
		*type = ZC_R_386_TLS_LE;
		return 0;

	case I386_MOD_GOTNTPOFF:
		*type = ZC_R_386_TLS_GOTIE;
		return 0;

	case I386_MOD_INDNTPOFF:
		*type = ZC_R_386_TLS_IE;
		return 0;

	case I386_MOD_TLSGD:
		*type = ZC_R_386_TLS_GD;
		return 0;

	case I386_MOD_DTPOFF:
		*type = ZC_R_386_TLS_LDO_32;
		return 0;

	default:
		break;
	}

	/* @PLT is for branch targets only. */
	return I386_ERR_MODIFIER;
}

/*
 * Chooses the relocation type of an immediate that holds a symbol: 0, or a negative I386_ERR_* code.
 *
 * Values referenced: [I386ABI] 3.3.1 Table 3.6 (8, 16, 32, GOTOFF), and [TLS] 4.2 and 4.4 (the @ntpoff and
 * @dtpoff expressions create TLS_LE and TLS_LDO_32).
 */
static int
i386_immediate_type(
	const struct as_expr *expr,
	unsigned form_operand,
	uint32_t *type)
{
	/* A signed byte holds a symbol that the assembler worked out to be a constant, as it is. */
	if ((form_operand == I386F_IMM8S16 || form_operand == I386F_IMM8S32) && expr->modifier == 0) {
		*type = ZC_R_386_8;
		return 0;
	}

	/* An unsigned byte holds an expression that the end of the assembly folds into a number. */
	if (form_operand == I386F_IMM8U && expr->modifier == 0) {
		*type = ZC_R_386_8;
		return 0;
	}

	/* A 16-bit immediate holds a symbol as it is. */
	if (form_operand == I386F_IMM16 && expr->modifier == 0) {
		*type = ZC_R_386_16;
		return 0;
	}

	/* Otherwise only a 32-bit immediate holds a symbol. */
	if (form_operand != I386F_IMM32)
		return I386_ERR_MODIFIER;

	/* The relocation follows the modifier written after the symbol. */
	switch (expr->modifier) {
	case 0:
		*type = ZC_R_386_32;
		return 0;

	case I386_MOD_GOTOFF:
		*type = ZC_R_386_GOTOFF;
		return 0;

	case I386_MOD_NTPOFF:
		*type = ZC_R_386_TLS_LE;
		return 0;

	case I386_MOD_DTPOFF:
		*type = ZC_R_386_TLS_LDO_32;
		return 0;

	default:
		break;
	}

	/* The other modifiers need a memory operand or a branch target. */
	return I386_ERR_MODIFIER;
}

/*
 * Writes the immediate or rel16 or rel32 field of an instruction, with its fixup when it holds a symbol.
 *
 * The branch field has the size of the operand (operand_size): 2 bytes in 16-bit code, 4 in 32-bit code.  The
 * address of the accumulator forms of mov has the size of the addresses (address_bits), and the offset of a far
 * pointer the size of the operands.  Returns 0, or a negative I386_ERR_* code.
 */
static int
i386_emit_immediate(
	struct i386_encoded *body,
	const struct i386_form *form,
	const struct i386_asm_inst *inst,
	unsigned operand_size,
	unsigned address_bits)
{
	const struct i386_asm_operand *operand;
	unsigned form_operand;
	unsigned size;
	uint32_t type;
	int symbolic;
	int status;

	/* Takes the operand and the size of the field from the form. */
	operand = &inst->op[form->imm_operand];
	form_operand = form->operands[form->imm_operand];
	size = i386_immediate_size(form_operand);
	symbolic = i386_is_symbolic(&operand->expr);

	/* A short branch target is a one-byte PC-relative field with a fixup: the core settles it when the target is near, or says it is out of reach. */
	if (form_operand == I386F_REL8 || form_operand == I386F_REL8F) {
		i386_add_fixup(body, body->length, 1, 1, ZC_R_386_PC8, &operand->expr);
		i386_put_bytes(body, 0, 1);
		return 0;
	}

	/* A branch target is always a PC-relative field with a fixup: R_386_PC16 or R_386_PC32, or R_386_PLT32 after @PLT. */
	if (form_operand == I386F_REL32) {
		size = 4;
		type = ZC_R_386_PC32;
		if (operand_size == 16) {
			size = 2;
			type = ZC_R_386_PC16;
		}
		if (operand->expr.modifier == I386_MOD_PLT && size == 4)
			type = ZC_R_386_PLT32;
		else if (operand->expr.modifier != 0)
			return I386_ERR_MODIFIER;
		i386_add_fixup(body, body->length, size, 1, type, &operand->expr);
		i386_put_bytes(body, 0, size);
		return 0;
	}

	/* The address of the accumulator forms and the offset of a far pointer are a field of the size of the addresses or of the operands. */
	if (form_operand == I386F_MOFFS || form_operand == I386F_IMMV) {
		size = address_bits / 8;
		if (form_operand == I386F_IMMV)
			size = operand_size / 8;
		if (symbolic) {
			if (size == 2 && operand->expr.modifier != 0)
				return I386_ERR_MODIFIER;
			type = ZC_R_386_16;
			if (size == 4) {
				if (form_operand == I386F_MOFFS) {
					status = i386_displacement_type(&operand->expr, &type);
					if (status != 0)
						return status;
				} else if (operand->expr.modifier != 0) {
					return I386_ERR_MODIFIER;
				} else {
					type = ZC_R_386_32;
				}
			}
			i386_add_fixup(body, body->length, size, 0, type, &operand->expr);
			i386_put_bytes(body, 0, size);
			return 0;
		}
		if (size == 2 && (operand->expr.value < -32768 || operand->expr.value > 65535)) {
			if (form_operand == I386F_IMMV)
				return I386_ERR_IMMEDIATE;
			return I386_ERR_DISPLACEMENT16;
		}
		if (size == 4 && (operand->expr.value < -2147483647 - 1 || operand->expr.value > 4294967295)) {
			if (form_operand == I386F_IMMV)
				return I386_ERR_IMMEDIATE;
			return I386_ERR_DISPLACEMENT;
		}
		i386_put_bytes(body, (uint64_t)operand->expr.value, size);
		return 0;
	}

	/* A constant is written as it is; its low bytes are what an operand of that size holds. */
	if (!symbolic) {
		i386_put_bytes(body, (uint64_t)operand->expr.value, size);
		return 0;
	}

	/* A symbol leaves the field zero and asks for a relocation by the modifier. */
	status = i386_immediate_type(&operand->expr, form_operand, &type);
	if (status != 0)
		return status;
	i386_add_fixup(body, body->length, size, 0, type, &operand->expr);
	if (form_operand == I386F_IMM8U)
		body->fixups[body->fixup_count - 1].flags = AS_FIXUP_FOLD_ONLY;
	i386_put_bytes(body, 0, size);

	/* Succeeded: the immediate is written. */
	return 0;
}

/*
 * Returns the message of a negative I386_ERR_* code.
 */
static const char *
i386_error_message(
	int code)
{
	/* Names what went wrong in the encoding of an operand. */
	switch (code) {
	case I386_ERR_MEMORY:
		return "invalid memory operand";

	case I386_ERR_DISPLACEMENT:
		return "displacement does not fit in 32 bits";

	case I386_ERR_MODIFIER:
		return "relocation modifier not allowed in this operand";

	case I386_ERR_DISPLACEMENT16:
		return "displacement does not fit in 16 bits";

	case I386_ERR_ADDRESS16:
		return "not a form of a 16-bit address";

	case I386_ERR_IMMEDIATE:
		return "immediate does not fit the operand";

	default:
		break;
	}

	/* A code this function does not know. */
	return "cannot encode the operand";
}

/*
 * Finds a register by name (written without the '%').
 */
static const struct i386_register_name *
i386_register_lookup(
	const char *text,
	size_t length)
{
	const struct i386_register_name *entry;
	char name[16];
	int matches;

	/* No register has a name this long. */
	if (length >= sizeof(name))
		return NULL;
	memcpy(name, text, length);
	name[length] = '\0';

	/* Compares the whole name against each row, in any case, as LLVM and GNU as read it. */
	for (entry = i386_register_names;
	     entry->name != NULL;
	     entry++) {
		matches = i386_names_equal_folded(name, entry->name);
		if (matches)
			return entry;
	}

	/* The name is no register. */
	return NULL;
}

/*
 * Finds a condition name and gives its tttn code: 1 when found, 0 when not.
 */
static int
i386_condition_lookup(
	const char *text,
	unsigned *code)
{
	const struct i386_condition_name *entry;
	int different;

	/* Looks the name up among the conditions and their aliases. */
	for (entry = i386_condition_aliases;
	     entry->name != NULL;
	     entry++) {
		different = strcmp(entry->name, text);
		if (different == 0) {
			*code = entry->code;
			return 1;
		}
	}

	/* No such condition. */
	return 0;
}

/*
 * Compares a modifier name as written, in either case, with a lower case name.
 */
static int
i386_names_equal_folded(
	const char *written,
	const char *lower)
{
	unsigned char letter;
	size_t index;

	/* Compares letter by letter, folding the written upper case letters. */
	for (index = 0;
	     written[index] != '\0';
	     index++) {
		letter = (unsigned char)written[index];
		if (letter >= 'A' && letter <= 'Z')
			letter = (unsigned char)(letter - 'A' + 'a');
		if (lower[index] == '\0')
			return 0;
		if (letter != (unsigned char)lower[index])
			return 0;
	}

	/* Equal only when the lower case name ends here too. */
	if (lower[index] != '\0')
		return 0;
	return 1;
}

/*
 * Reads "%name" naming a register of the table: 0, or -1 after a diagnostic.
 */
static int
i386_read_register_token(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct i386_register_name **entry)
{
	struct as_token token;
	char name[16];
	int unsupported;
	int status;

	/* The register begins with a '%'. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_PUNCT || token.punct != '%') {
		zc_error(as_diag(ctx), as_location(ctx), "expected a register");
		return -1;
	}

	/* Its name follows. */
	status = as_lex_next(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind != AS_TOK_NAME) {
		zc_error(as_diag(ctx), as_location(ctx), "expected a register name after '%%'");
		return -1;
	}

	/* A register of 64-bit code is named in the message. */
	if (token.length < sizeof(name)) {
		memcpy(name, token.text, token.length);
		name[token.length] = '\0';
		unsupported = i386_name_listed(name, i386_unsupported_register_names);
		if (unsupported) {
			zc_error(as_diag(ctx), as_location(ctx), "the register %%%s is not available in 32-bit code", name);
			return -1;
		}
	}

	/* Finds the register in the table. */
	*entry = i386_register_lookup(token.text, token.length);
	if (*entry == NULL) {
		zc_error(as_diag(ctx), as_location(ctx), "unknown register '%%%.*s'", (int)token.length, token.text);
		return -1;
	}

	/* Succeeded: the register is found. */
	return 0;
}

/*
 * Parses a register operand whose name has been read: general or x87.
 */
static int
i386_parse_register(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const char *name,
	struct i386_asm_operand *operand)
{
	const struct i386_register_name *entry;
	struct as_token token;
	size_t length;
	int matches;
	int accepted;
	int unsupported;
	int status;

	/* An x87 register is st or st(i). */
	matches = i386_names_equal_folded(name, "st");
	if (matches) {
		operand->kind = I386_OPD_ST;
		operand->reg = CG_REG_NONE;
		operand->st_index = 0;
		accepted = as_lex_accept(lex, '(');
		if (!accepted)
			return 0;
		status = as_lex_next(lex, &token);
		if (status != 0)
			return -1;
		if (token.kind != AS_TOK_NUMBER || token.number > 7) {
			zc_error(as_diag(ctx), as_location(ctx), "the x87 register number must be 0 to 7");
			return -1;
		}
		operand->st_index = (unsigned)token.number;
		accepted = as_lex_accept(lex, ')');
		if (!accepted) {
			zc_error(as_diag(ctx), as_location(ctx), "expected ')' after the x87 register number");
			return -1;
		}
		return 0;
	}

	/* A register of 64-bit code is not available. */
	unsupported = i386_name_listed(name, i386_unsupported_register_names);
	if (unsupported) {
		zc_error(as_diag(ctx), as_location(ctx), "the register %%%s is not available in 32-bit code", name);
		return -1;
	}

	/* Finds the name in the table. */
	length = strlen(name);
	entry = i386_register_lookup(name, length);
	if (entry == NULL) {
		zc_error(as_diag(ctx), as_location(ctx), "unknown register '%%%s'", name);
		return -1;
	}

	/* Takes the register, its size and whether it is a high byte. */
	operand->kind = I386_OPD_REG;
	operand->reg = entry->reg;
	operand->size = entry->size;
	operand->high_byte = entry->high_byte;

	/* Succeeded: the register operand is parsed. */
	return 0;
}

/*
 * Parses the registers inside the parentheses of a memory operand: base, index and scale.
 *
 * The opening parenthesis has been read.  Returns 0, or -1 after a diagnostic.
 */
static int
i386_parse_address_registers(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct i386_asm_operand *operand)
{
	const struct i386_register_name *entry;
	struct as_token token;
	int accepted;
	int status;

	/* The base register, when one is written before the first comma. */
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind == AS_TOK_PUNCT && token.punct == '%') {
		status = i386_read_register_token(ctx, lex, &entry);
		if (status != 0)
			return -1;
		if (entry->size != 4 && entry->size != 2) {
			zc_error(as_diag(ctx), as_location(ctx), "the base of a memory operand must be a 16-bit or a 32-bit register");
			return -1;
		}
		operand->base = entry->reg;
		operand->addr_bits = entry->size * 8;
	}

	/* The index register and its scale follow a comma. */
	accepted = as_lex_accept(lex, ',');
	if (accepted) {
		status = i386_read_register_token(ctx, lex, &entry);
		if (status != 0)
			return -1;
		if ((entry->size != 4 && entry->size != 2) || (entry->size == 4 && entry->reg == I386_ESP)) {
			zc_error(as_diag(ctx), as_location(ctx), "the index of a memory operand must be a 16-bit register or a 32-bit register other than %%esp");
			return -1;
		}
		if (operand->addr_bits != 0 && operand->addr_bits != entry->size * 8) {
			zc_error(as_diag(ctx), as_location(ctx), "the registers of a memory operand must be all 16-bit or all 32-bit");
			return -1;
		}
		operand->index = entry->reg;
		operand->addr_bits = entry->size * 8;

		/* The scale is 1, 2, 4 or 8, and 1 when not written. */
		accepted = as_lex_accept(lex, ',');
		if (accepted) {
			status = as_lex_next(lex, &token);
			if (status != 0)
				return -1;
			if (token.kind != AS_TOK_NUMBER) {
				zc_error(as_diag(ctx), as_location(ctx), "the scale must be 1, 2, 4 or 8");
				return -1;
			}
			if (token.number != 1 && token.number != 2 && token.number != 4 && token.number != 8) {
				zc_error(as_diag(ctx), as_location(ctx), "the scale must be 1, 2, 4 or 8");
				return -1;
			}
			operand->scale = (unsigned)token.number;
		}
	}

	/* The closing parenthesis. */
	accepted = as_lex_accept(lex, ')');
	if (!accepted) {
		zc_error(as_diag(ctx), as_location(ctx), "expected ')' in the memory operand");
		return -1;
	}

	/* Succeeded: the registers are read. */
	return 0;
}

/*
 * Parses a memory operand or a bare address: [disp][(base, index, scale)].
 *
 * A segment override already read is in operand->segment.  Returns 0, or -1
 * after a diagnostic.
 */
static int
i386_parse_memory(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct i386_asm_operand *operand)
{
	struct as_lexer saved;
	struct as_token token;
	int has_parentheses;
	int has_displacement;
	int status;

	/* Looks at the first token: '(' opens the registers only when a register or comma follows it. */
	has_parentheses = 0;
	has_displacement = 0;
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind == AS_TOK_PUNCT && token.punct == '(') {
		saved = *lex;
		as_lex_next(lex, &token);
		status = as_lex_peek(lex, &token);
		if (status != 0)
			return -1;
		if (token.kind == AS_TOK_PUNCT && (token.punct == '%' || token.punct == ',')) {
			has_parentheses = 1;
		} else {
			*lex = saved;
		}
	}

	/* The displacement is an expression, which may be followed by the parentheses. */
	if (!has_parentheses) {
		status = as_parse_expr(ctx, lex, &operand->expr);
		if (status != 0)
			return -1;
		has_displacement = 1;
		has_parentheses = as_lex_accept(lex, '(');
	}

	/* Reads the registers inside the parentheses. */
	if (has_parentheses) {
		status = i386_parse_address_registers(ctx, lex, operand);
		if (status != 0)
			return -1;
	}

	/* No displacement written is the constant 0. */
	if (!has_displacement) {
		operand->expr.is_constant = 1;
		operand->expr.value = 0;
	}

	/* An expression alone is a branch target, unless a segment override made it an address. */
	operand->kind = I386_OPD_MEM;
	if (!has_parentheses && operand->segment == 0)
		operand->kind = I386_OPD_TARGET;

	/* Succeeded: the memory operand or target is parsed. */
	return 0;
}

/*
 * Returns the I386_SEGMENT_* number of a segment register name, 0 when the name is none.
 */
static unsigned
i386_segment_number(
	const char *name)
{
	unsigned index;
	int different;

	/* Compares the name with the six names. */
	for (index = 0;
	     index < 6;
	     index++) {
		different = strcmp(name, i386_segment_names[index]);
		if (different == 0)
			return index + I386_SEGMENT_ES;
	}

	/* The name is no segment register. */
	return 0;
}

/*
 * Returns a mnemonic, a prefix word or a register name in lower case, in
 * lowered, as LLVM and GNU as read it in any case; one too long for lowered
 * names nothing and is returned as written.
 */
static const char *
i386_fold_word(
	const char *written,
	char *lowered,
	size_t size)
{
	size_t length;
	size_t index;

	length = strlen(written);
	if (length >= size)
		return written;
	for (index = 0; index <= length; index++) {
		lowered[index] = written[index];
		if (written[index] >= 'A' && written[index] <= 'Z')
			lowered[index] = (char)(written[index] - 'A' + 'a');
	}

	/* Succeeded: the word in lower case. */
	return lowered;
}

/*
 * Tells whether a name is one of the names of a list ended by NULL, in any case.
 */
static int
i386_name_listed(
	const char *name,
	const char *const *list)
{
	unsigned index;
	int matches;

	/* Compares the name with each name of the list. */
	for (index = 0;
	     list[index] != NULL;
	     index++) {
		matches = i386_names_equal_folded(name, list[index]);
		if (matches)
			return 1;
	}

	/* The name is not in the list. */
	return 0;
}

/*
 * Appends a piece of text, keeping the text terminated: 0, or -1 when it does not fit.
 */
static int
i386_text_append(
	char *text,
	size_t size,
	size_t *used,
	const char *piece)
{
	size_t length;

	/* The piece and the terminating NUL must fit. */
	length = strlen(piece);
	if (*used + length + 1 > size)
		return -1;

	/* Copies the piece, with its NUL. */
	memcpy(text + *used, piece, length + 1);
	*used += length;

	/* Succeeded: the piece is in the text. */
	return 0;
}

/*
 * Appends a decimal number: 0, or -1 when it does not fit.
 */
static int
i386_format_number(
	char *text,
	size_t size,
	size_t *used,
	int64_t value)
{
	char digits[32];
	int status;

	/* Writes the number, with a minus sign for a negative one. */
	sprintf(digits, "%ld", (long)value);
	status = i386_text_append(text, size, used, digits);
	if (status != 0)
		return -1;

	/* Succeeded: the number is in the text. */
	return 0;
}

/*
 * Appends an expression: a number, or sym<id> with +N or -N for one that holds a symbol.
 *
 * A constant 0 is left out when always is 0.
 */
static int
i386_format_expression(
	char *text,
	size_t size,
	size_t *used,
	const struct as_expr *expr,
	int always)
{
	char digits[32];
	int symbolic;
	int status;

	/* A constant is its number. */
	symbolic = i386_is_symbolic(expr);
	if (!symbolic) {
		if (expr->value == 0 && !always)
			return 0;
		status = i386_format_number(text, size, used, expr->value);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A symbol is written by its number, and so is a symbol subtracted. */
	if (expr->symbol != 0) {
		sprintf(digits, "sym%lu", (unsigned long)expr->symbol);
		status = i386_text_append(text, size, used, digits);
		if (status != 0)
			return -1;
	}
	if (expr->minus_symbol != 0) {
		sprintf(digits, "-sym%lu", (unsigned long)expr->minus_symbol);
		status = i386_text_append(text, size, used, digits);
		if (status != 0)
			return -1;
	}

	/* The constant part follows with its sign. */
	if (expr->value > 0) {
		status = i386_text_append(text, size, used, "+");
		if (status != 0)
			return -1;
	}
	if (expr->value != 0) {
		status = i386_format_number(text, size, used, expr->value);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the expression is in the text. */
	return 0;
}

/*
 * Tells whether a mnemonic is a call, a jump or a conditional jump.
 */
static int
i386_is_branch_mnemonic(
	const char *mnemonic)
{
	static const char *const fixed[] = {
		"call", "calll", "callw", "jmp", "loop", "loope", "loopz", "loopne", "loopnz", "jcxz", "jecxz", NULL
	};
	char base[I386_MNEMONIC_SIZE];
	unsigned condition;
	unsigned index;
	int different;
	int resolved;

	/* The unconditional ones, and the loops and the jumps on the count register. */
	for (index = 0;
	     fixed[index] != NULL;
	     index++) {
		different = strcmp(mnemonic, fixed[index]);
		if (different == 0)
			return 1;
	}

	/* A conditional jump is j and a condition name. */
	if (mnemonic[0] == 'j') {
		resolved = i386_resolve_mnemonic(mnemonic, base, &condition);
		if (resolved > 0)
			return 1;
	}

	/* Anything else is no branch. */
	return 0;
}

/*
 * Writes a mnemonic with a condition code in its first spelling: 0, or -1 when it does not fit.
 */
static int
i386_format_mnemonic(
	const char *mnemonic,
	char *name,
	size_t size)
{
	char base[I386_MNEMONIC_SIZE];
	const char *condition_name;
	unsigned condition;
	size_t length;
	int resolved;

	/* A mnemonic that is not a condition one, or that is unknown, is written as it is. */
	length = strlen(mnemonic);
	if (length >= size)
		return -1;
	resolved = i386_resolve_mnemonic(mnemonic, base, &condition);
	if (resolved <= 0) {
		strcpy(name, mnemonic);
		return 0;
	}

	/* A condition one is written with the first spelling of its condition. */
	condition_name = i386_canonical_conditions[condition];
	if (base[0] == 'j')
		sprintf(name, "j%s", condition_name);
	else if (base[0] == 's')
		sprintf(name, "set%s", condition_name);
	else
		sprintf(name, "cmov%s%s", condition_name, base + strlen("cmov<cc>"));

	/* Succeeded: the name is written. */
	return 0;
}

/*
 * Appends the text of one operand: 0, or -1 when it does not fit.
 */
static int
i386_format_operand(
	const struct i386_asm_inst *inst,
	const struct i386_asm_operand *operand,
	char *text,
	size_t size,
	size_t *used)
{
	const struct i386_register_name *entry;
	char piece[16];
	cg_reg base;
	cg_reg index;
	unsigned register_shift;
	int is_branch;
	int symbolic;
	int status;

	/* An indirect operand begins with a star. */
	if (operand->indirect) {
		status = i386_text_append(text, size, used, "*");
		if (status != 0)
			return -1;
	}

	/* A register is its name with a '%'. */
	if (operand->kind == I386_OPD_REG) {
		for (entry = i386_register_names;
		     entry->name != NULL;
		     entry++) {
			if (entry->reg != operand->reg)
				continue;
			if (entry->size != operand->size)
				continue;
			if (entry->high_byte != (operand->high_byte != 0))
				continue;
			break;
		}
		if (entry->name == NULL)
			return -1;
		sprintf(piece, "%%%s", entry->name);
		status = i386_text_append(text, size, used, piece);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A segment register is %es and the others, a control register %cr0 and the others. */
	if (operand->kind == I386_OPD_SREG) {
		sprintf(piece, "%%%s", i386_segment_names[operand->reg]);
		status = i386_text_append(text, size, used, piece);
		if (status != 0)
			return -1;
		return 0;
	}
	if (operand->kind == I386_OPD_CREG) {
		sprintf(piece, "%%cr%u", (unsigned)operand->reg);
		status = i386_text_append(text, size, used, piece);
		if (status != 0)
			return -1;
		return 0;
	}

	/* An x87 register is %st, or %st(i) for i above 0. */
	if (operand->kind == I386_OPD_ST) {
		if (operand->st_index == 0) {
			status = i386_text_append(text, size, used, "%st");
		} else {
			sprintf(piece, "%%st(%u)", operand->st_index);
			status = i386_text_append(text, size, used, piece);
		}
		if (status != 0)
			return -1;
		return 0;
	}

	/* An immediate is '$' and its number. */
	if (operand->kind == I386_OPD_IMM) {
		status = i386_text_append(text, size, used, "$");
		if (status != 0)
			return -1;
		status = i386_format_expression(text, size, used, &operand->expr, 1);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A target of a call or jump counts from the start of the instruction. */
	is_branch = i386_is_branch_mnemonic(inst->mnemonic);
	if (operand->kind == I386_OPD_TARGET && is_branch && !operand->indirect) {
		struct as_expr target;

		/* A constant distance is taken modulo 2^32 and read as a signed 32-bit number. */
		target = operand->expr;
		symbolic = i386_is_symbolic(&target);
		if (!symbolic) {
			target.value = (int64_t)((uint64_t)target.value & 0xFFFFFFFFU);
			if (target.value >= ((int64_t)1 << 31))
				target.value -= (int64_t)1 << 32;
			status = i386_text_append(text, size, used, ".");
			if (status != 0)
				return -1;
			if (target.value >= 0) {
				status = i386_text_append(text, size, used, "+");
				if (status != 0)
					return -1;
			}
		}
		status = i386_format_expression(text, size, used, &target, 1);
		if (status != 0)
			return -1;
		return 0;
	}

	/* A segment override is written before the address. */
	if (operand->kind == I386_OPD_MEM && operand->segment != 0) {
		sprintf(piece, "%%%s:", i386_segment_names[operand->segment - I386_SEGMENT_ES]);
		status = i386_text_append(text, size, used, piece);
		if (status != 0)
			return -1;
	}

	/* A bare address, or a memory operand: the displacement, and the registers in parentheses. */
	base = operand->base;
	index = operand->index;
	if (operand->kind == I386_OPD_TARGET) {
		base = CG_REG_NONE;
		index = CG_REG_NONE;
	}
	status = i386_format_expression(text, size, used, &operand->expr, base == CG_REG_NONE && index == CG_REG_NONE);
	if (status != 0)
		return -1;
	if (base == CG_REG_NONE && index == CG_REG_NONE)
		return 0;

	/* The registers: the base, then the index with its scale (written even when 1). */
	status = i386_text_append(text, size, used, "(");
	if (status != 0)
		return -1;
	register_shift = 0;
	if (operand->addr_bits == 16)
		register_shift = 8;
	if (base != CG_REG_NONE) {
		sprintf(piece, "%%%s", i386_register_names[base - I386_EAX + register_shift].name);
		status = i386_text_append(text, size, used, piece);
		if (status != 0)
			return -1;
	}
	if (index != CG_REG_NONE) {
		sprintf(piece, ",%%%s,%u", i386_register_names[index - I386_EAX + register_shift].name, operand->scale);
		status = i386_text_append(text, size, used, piece);
		if (status != 0)
			return -1;
	}
	status = i386_text_append(text, size, used, ")");
	if (status != 0)
		return -1;

	/* Succeeded: the operand is in the text. */
	return 0;
}
