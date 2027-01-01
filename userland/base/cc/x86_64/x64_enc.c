/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The x86_64 instruction encoder of the assembler: AT&T operands into
 * prefixes, REX, opcode, ModRM, SIB, displacement and immediate, from a
 * table of forms grouped by mnemonic (the shorter encoding first), and the
 * fixups of fields that hold symbols.
 *
 * jmp and the conditional jumps to a label take the two-byte rel8 form when
 * the assembler's relaxation says that it reaches, and the rel32 form
 * otherwise; call is always rel32, and loop, jrcxz and jecxz, which have no
 * longer form, are always rel8.  The i386 encoder hands its 64-bit code
 * (.code64) here, where a branch keeps the rel32 form, and then a field left
 * to the linker takes the i386 relocation that patches it in the same way.
 *
 * An instruction is written in this order: the prefix words data16, addr32 and
 * a segment register as they were written, a repeat prefix, a segment override,
 * the address-size prefix, the operand-size prefix, the mandatory prefix of an
 * SSE instruction, the LOCK prefix, the REX prefix, the opcode, the ModRM byte,
 * the SIB byte, the displacement and the immediate.
 *
 * A form is chosen by trying the forms of the mnemonic in table order and
 * taking the first whose operands accept what was written; the forms of a
 * mnemonic are ordered so that this is the shortest encoding, and
 * register-to-register moves and arithmetic use the form whose ModRM reg
 * field holds the source.  An immediate of an operand of n bits is accepted
 * from -2^(n-1) to 2^n-1 and its low n bits are written; the sign-extended
 * 8-bit form of a wider operation accepts only -128 to 127, and a 64-bit
 * operation takes a 32-bit immediate only from -2^31 to 2^31-1.
 *
 * A mnemonic written without its size letter takes the size of its general
 * register operand.  The shorter encodings are in a table of their own
 * (x64_short_forms), which is searched first, so that every spelling of an
 * instruction takes its shortest encoding.
 *
 * A field that holds a symbol is left as zeros with a fixup.  The fixup of a
 * PC-relative field carries the distance from the field to the end of the
 * instruction (pc_bias), which the assembler adds to the addend: the
 * hardware counts the displacement from the next instruction, the
 * relocation from the field.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "x86_64/x64.h"
#include "i386/i386.h"

/* The architecture's limit on the length of one instruction. */
#define X64_MAX_INSTRUCTION	15

/* The size of the buffer a mnemonic is copied into: the longest mnemonic is "cvttsd2sil". */
#define X64_MNEMONIC_SIZE	24

/* The prefix bytes the encoder writes before the opcode (SDM Vol. 2, 2.1.1 Instruction Prefixes). */
#define X64_PREFIX_LOCK		0xF0
#define X64_PREFIX_REP		0xF3	/* rep, repe, repz */
#define X64_PREFIX_REPNE	0xF2	/* repne, repnz */
#define X64_PREFIX_SEGMENT_ES	0x26
#define X64_PREFIX_SEGMENT_CS	0x2E
#define X64_PREFIX_SEGMENT_SS	0x36
#define X64_PREFIX_SEGMENT_DS	0x3E
#define X64_PREFIX_SEGMENT_FS	0x64
#define X64_PREFIX_SEGMENT_GS	0x65
#define X64_PREFIX_ADDRESS_SIZE	0x67
#define X64_PREFIX_OPERAND_SIZE	0x66
#define X64_PREFIX_REX_W	0x48	/* the REX prefix with the W bit alone */

/* The length of a jump in its short form: the opcode and the rel8 field. */
#define X64_SHORT_BRANCH_LENGTH	2U

/* The most prefix words one statement has: data16, addr32, a segment, rex64, and lock or a repeat prefix. */
#define X64_PREFIX_WORDS	5

/*
 * The bits of the REX prefix an instruction needs (SDM Vol. 2, 2.2.1, Table 2-4),
 * kept in the low four bits, and a flag of the encoder's own in bit 4 that
 * asks for the prefix with no bit set, which spl, bpl, sil and dil need.
 */
#define X64_REX_W		0x08
#define X64_REX_R		0x04
#define X64_REX_X		0x02
#define X64_REX_B		0x01
#define X64_REX_FORCED		0x10

/* The relocation modifiers of the operand syntax, as x64_as_modifier numbers them. */
#define X64_MODIFIER_PLT	1U
#define X64_MODIFIER_GOTPCREL	2U
#define X64_MODIFIER_TPOFF	3U
#define X64_MODIFIER_GOTTPOFF	4U
#define X64_MODIFIER_TLSGD	5U
#define X64_MODIFIER_TLSLD	6U
#define X64_MODIFIER_DTPOFF	7U

/* What a failed part of an encoding reports; x64_error_message turns a code into the message. */
#define X64_ERR_MEMORY		(-1)
#define X64_ERR_DISPLACEMENT	(-2)
#define X64_ERR_MODIFIER	(-3)
#define X64_ERR_IMMEDIATE	(-4)

/*
 * The slot of the assembler's target state that tells the 64-bit mode (0) from the 16-bit and 32-bit ones (1), whose
 * instructions the i386 encoder writes in the mode its own slot holds.
 */
#define X64_MODE_SLOT		1
#define X64_MODE_64		0
#define X64_MODE_LEGACY		1

/*
 * The ids of the control registers: the encoder's own, above every id the code
 * generator uses, so that the hardware number of %crN is the id less
 * X64_CR_BASE.  The parser gives an id only to the registers the assembler
 * accepts.
 */
#define X64_CR_BASE		X64_REG_LIMIT
#define X64_CR0			(X64_CR_BASE + 0U)
#define X64_CR2			(X64_CR_BASE + 2U)
#define X64_CR3			(X64_CR_BASE + 3U)
#define X64_CR4			(X64_CR_BASE + 4U)
#define X64_CR8			(X64_CR_BASE + 8U)

/*
 * The ids of the segment registers, after those of the control registers, so
 * that the hardware number (es 0, cs 1, ss 2, ds 3, fs 4, gs 5) is the id less
 * X64_SREG_BASE.
 */
#define X64_SREG_BASE		(X64_CR_BASE + 16U)
#define X64_SREG_CS		(X64_SREG_BASE + 1U)
#define X64_SREG_FS		(X64_SREG_BASE + 4U)
#define X64_SREG_GS		(X64_SREG_BASE + 5U)

/*
 * The ids of the debug registers, after those of the segment registers, so that
 * the hardware number of %drN is the id less X64_DR_BASE.
 */
#define X64_DR_BASE		(X64_SREG_BASE + 8U)
#define X64_DR7			(X64_DR_BASE + 7U)

/*
 * The ids of the high byte registers %ah, %ch, %dh and %bh, after those of the
 * debug registers.  The hardware numbers are 4 to 7, which are %spl, %bpl, %sil
 * and %dil in an instruction that has a REX prefix, so a high byte register is
 * refused there.
 */
#define X64_HIGH_BYTE_BASE	(X64_DR_BASE + 8U)
#define X64_AH			(X64_HIGH_BYTE_BASE + 0U)
#define X64_CH			(X64_HIGH_BYTE_BASE + 1U)
#define X64_DH			(X64_HIGH_BYTE_BASE + 2U)
#define X64_BH			(X64_HIGH_BYTE_BASE + 3U)
#define X64_HIGH_BYTE_NUMBER	4U

/* The size an x87 register operand carries in x64_asm_operand.size. */
#define X64_SIZE_X87		10

/*
 * What one operand position of a form accepts.
 */
enum x64_form_operand {
	X64F_NONE,
	X64F_R8, X64F_R16, X64F_R32, X64F_R64,
	X64F_RM8, X64F_RM16, X64F_RM32, X64F_RM64,	/* register or memory of that size */
	X64F_M,		/* memory of any size (lea) */
	X64F_M16, X64F_M32, X64F_M64, X64F_M80,
	X64F_XMM, X64F_XMM_M32, X64F_XMM_M64, X64F_XMM_M128,
	X64F_IMM8,	/* sign-extended 8-bit: the value fits in -128..127 */
	X64F_IMM8U,	/* 8-bit unsigned (int, shift counts): 0..255 */
	X64F_IMM16,
	X64F_IMM32,	/* sign-extended 32-bit, or a symbol (R_X86_64_32S; R_X86_64_32 when the operand is 32 bits wide) */
	X64F_IMM32U,	/* zero-extended 32-bit (movl $sym: R_X86_64_32) */
	X64F_IMM64,
	X64F_IMM8W,	/* as X64F_IMM8, where the operand is 16 bits wide: 0xff80..0xffff are the same values as -128..-1 */
	X64F_IMM8L,	/* as X64F_IMM8, where the operand is 32 bits wide: 0xffffff80..0xffffffff are the same values as -128..-1 */
	X64F_ONE,	/* the immediate 1, which the opcode holds (shifts and rotates) */
	X64F_REL32,
	X64F_REL8,	/* the 8-bit displacement of loop and jrcxz */
	X64F_CL,	/* the %cl register */
	X64F_ST0,	/* %st */
	X64F_STI,	/* %st(i) */
	X64F_CR,	/* a control register: %cr0, %cr2, %cr3, %cr4 or %cr8 */
	X64F_SREG,	/* a segment register, the source of a store */
	X64F_SREG_LOAD,	/* a segment register other than %cs, the destination of a load */
	X64F_FS,	/* the %fs register */
	X64F_GS,	/* the %gs register */
	X64F_DR,	/* a debug register: %dr0 to %dr7 */
	X64F_AL, X64F_AX, X64F_EAX, X64F_RAX,	/* the accumulator of that size */
	X64F_DX,	/* the %dx register, the port of in and out */
	X64F_YMM,	/* a YMM register (VEX.256) */
	X64F_YMM_M256	/* a YMM register or 256-bit memory */
};

/* How the ModRM byte and the opcode's low bits are formed. */
#define X64_MODRM_NONE	(-1)	/* no ModRM */
#define X64_MODRM_REG	(-2)	/* reg field from the register operand */
#define X64_PLUS_R	(-3)	/* register number added to the last opcode byte */
#define X64_PLUS_I	(-4)	/* st(i) index added to the last opcode byte */
/* 0..7: the /digit opcode extension in the reg field */

/*
 * One encodable form of one mnemonic.
 */
struct x64_form {
	const char *mnemonic;		/* full AT&T spelling with suffix */
	unsigned char operand_count;
	unsigned char operands[3];	/* enum x64_form_operand, AT&T order */
	unsigned char operand_size;	/* 2 emits the 0x66 operand-size prefix; 0 otherwise */
	unsigned char mandatory_prefix;	/* 0, 0x66, 0xF2, 0xF3 (before REX) */
	unsigned char rex_w;
	unsigned char opcode_length;
	unsigned char opcode[3];
	signed char modrm;		/* X64_MODRM_* or 0..7 */
	signed char reg_operand;	/* operand index into the reg field / +r, or -1 */
	signed char rm_operand;		/* operand index into r/m, or -1 */
	signed char imm_operand;	/* operand index of the immediate or the relative displacement, or -1 */
};

/*
 * A second spelling of a mnemonic: the same instruction with its size letter written or left out.
 */
struct x64_mnemonic_alias {
	const char *written;		/* the spelling the source may use */
	const char *mnemonic;		/* the spelling the forms have */
};

/*
 * Which operands tell the size of an instruction whose mnemonic has no size letter.
 */
enum x64_size_rule {
	X64_SIZE_ANY,			/* the last general register among the operands */
	X64_SIZE_DESTINATION,		/* the last operand: a shift count does not tell the size */
	X64_SIZE_IN,			/* the accumulator, the second operand */
	X64_SIZE_OUT			/* the first of two operands: the accumulator of out, the source of crc32 */
};

/*
 * One instruction that may be written without its size letter.
 */
struct x64_sized_instruction {
	const char *name;		/* the mnemonic without the letter */
	unsigned char rule;		/* enum x64_size_rule */
	char unsized_letter;		/* the letter when no operand is a general register, or 0 when the size is then not known */
};

/*
 * What an operand of a string instruction stands for.
 */
enum x64_string_role {
	X64_STRING_SOURCE,		/* memory at (%rsi), with the override that is written, if any */
	X64_STRING_DESTINATION,		/* memory at (%rdi), which takes no override but %es */
	X64_STRING_ACCUMULATOR,		/* %al, %ax, %eax or %rax */
	X64_STRING_PORT			/* %dx */
};

/*
 * One string instruction: its name without the size letter and the operands that may be written with it.
 */
struct x64_string_instruction {
	const char *name;
	unsigned char roles[2];		/* enum x64_string_role, AT&T order */
};

/*
 * Condition names and aliases -> tttn, for j<cc> and set<cc>.
 */
struct x64_condition_name {
	const char *name;		/* "e", "z", "ne", "nz", ... */
	unsigned char code;
};

/*
 * Register names -> (id, size), for the parser.
 */
struct x64_register_name {
	const char *name;		/* without '%' */
	cg_reg reg;
	unsigned char size;		/* 1, 2, 4, 8, 16 (XMM) */
	unsigned char needs_rex;	/* spl, bpl, sil, dil */
};

/*
 * One relocation modifier of the operand syntax: the name written after '@' and its number.
 */
struct x64_modifier_name {
	const char *name;		/* lower case; the written name is compared without regard to case */
	unsigned number;
};

static int x64_as_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);
static void x64_relax_branch(struct as_ctx *ctx, const struct x64_asm_inst *inst, struct x64_encoded *encoded);
static int x64_reloc_uses_got(uint32_t type);
static int x64_i386_fixup(struct as_ctx *ctx, struct as_fixup *fixup);
static int x64_as_apply_fixup(struct as_ctx *ctx, const struct as_fixup *fixup, unsigned char *place, int64_t value);
static unsigned x64_as_modifier(const char *name);
static int x64_as_directive(struct as_ctx *ctx, const char *name, struct as_lexer *lex);
static uint32_t x64_as_data_reloc(unsigned size, int pc_relative, unsigned modifier);
static int x64_as_fill_code(unsigned char *out, size_t size);
static int x64_as_fill_code_at(struct as_ctx *ctx, unsigned char *out, size_t size);
static int x64_as_is_tls_reloc(uint32_t type);

/*
 * The forms, grouped by mnemonic; within a mnemonic the shorter encoding first
 * (an imm8 form before the imm32 form) so that the first match is the shortest.
 * The mnemonics "j<cc>" and "set<cc>" stand for the sixteen condition codes,
 * which are added to the last opcode byte.
 */
static const struct x64_form x64_forms[] = {
	/* Values referenced: [SDM2] Vol.2 MOV instruction page, Opcode table (88, 89, 8A, 8B, B0+rb, B8+rw/rd, C6 /0, C7 /0), and MOVABS (REX.W + B8+rd io). */
	{ "movb", 2, { X64F_IMM8U, X64F_R8, X64F_NONE }, 0, 0x00, 0, 1, { 0xB0, 0x00, 0x00 }, X64_PLUS_R, 1, -1, 0 },
	{ "movb", 2, { X64F_R8, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x88, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movb", 2, { X64F_RM8, X64F_R8, X64F_NONE }, 0, 0x00, 0, 1, { 0x8A, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xC6, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "movw", 2, { X64F_IMM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0xB8, 0x00, 0x00 }, X64_PLUS_R, 1, -1, 0 },
	{ "movw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x89, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x8B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movw", 2, { X64F_IMM16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xC7, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "movl", 2, { X64F_IMM32U, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0xB8, 0x00, 0x00 }, X64_PLUS_R, 1, -1, 0 },
	{ "movl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x89, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x8B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movl", 2, { X64F_IMM32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xC7, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "movq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x89, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x8B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movq", 2, { X64F_IMM32, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xC7, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "movabsq", 2, { X64F_IMM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0xB8, 0x00, 0x00 }, X64_PLUS_R, 1, -1, 0 },
	{ "movabs", 2, { X64F_IMM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0xB8, 0x00, 0x00 }, X64_PLUS_R, 1, -1, 0 },
	/* A 64-bit immediate that the sign-extended 32-bit field cannot hold takes the B8+rd io form of movabs. */
	{ "movq", 2, { X64F_IMM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0xB8, 0x00, 0x00 }, X64_PLUS_R, 1, -1, 0 },

	/* Values referenced: [SDM2] Vol.2 MOV instruction page (MOVQ between an XMM register and a 64-bit register is the MOVQ page: 66 REX.W 0F 6E /r and 66 REX.W 0F 7E /r). */
	{ "movq", 2, { X64F_XMM, X64F_RM64, X64F_NONE }, 0, 0x66, 1, 2, { 0x0F, 0x7E, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movq", 2, { X64F_RM64, X64F_XMM, X64F_NONE }, 0, 0x66, 1, 2, { 0x0F, 0x6E, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 MOVQ instruction page (between XMM registers), Opcode table (F3 0F 7E /r). */
	{ "movq", 2, { X64F_XMM, X64F_XMM, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x7E, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 MOVSX/MOVSXD and MOVZX instruction pages, Opcode tables (0F BE, 0F BF, 63, 0F B6, 0F B7). */
	{ "movsbw", 2, { X64F_RM8, X64F_R16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xBE, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsbl", 2, { X64F_RM8, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xBE, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsbq", 2, { X64F_RM8, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xBE, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movswl", 2, { X64F_RM16, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xBF, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movswq", 2, { X64F_RM16, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xBF, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movslq", 2, { X64F_RM32, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x63, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzbw", 2, { X64F_RM8, X64F_R16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xB6, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzbl", 2, { X64F_RM8, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xB6, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzbq", 2, { X64F_RM8, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xB6, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzwl", 2, { X64F_RM16, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xB7, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzwq", 2, { X64F_RM16, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xB7, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/*
	 * The same extending moves named by the size of the source alone: the destination register gives the other size.
	 * With no register destination movsb, movsw and movsl are the string instructions, whose forms are below.
	 */
	{ "movsb", 2, { X64F_RM8, X64F_R16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xBE, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsb", 2, { X64F_RM8, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xBE, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsb", 2, { X64F_RM8, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xBE, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsw", 2, { X64F_RM16, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xBF, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsw", 2, { X64F_RM16, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xBF, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsl", 2, { X64F_RM32, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x63, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzb", 2, { X64F_RM8, X64F_R16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xB6, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzb", 2, { X64F_RM8, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xB6, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzb", 2, { X64F_RM8, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xB6, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzw", 2, { X64F_RM16, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xB7, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzw", 2, { X64F_RM16, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xB7, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/*
	 * The extending moves named by neither size, as the manual names them: both registers give the sizes.
	 * A memory source is a byte only with a 16-bit destination, where no other size fits; elsewhere its size is unknown.
	 */
	{ "movzx", 2, { X64F_RM8, X64F_R16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xB6, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzx", 2, { X64F_R8, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xB6, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzx", 2, { X64F_R8, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xB6, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzx", 2, { X64F_R16, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xB7, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movzx", 2, { X64F_R16, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xB7, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsx", 2, { X64F_RM8, X64F_R16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xBE, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsx", 2, { X64F_R8, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xBE, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsx", 2, { X64F_R8, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xBE, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsx", 2, { X64F_R16, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xBF, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsx", 2, { X64F_R16, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xBF, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsx", 2, { X64F_R32, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x63, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 LEA instruction page, Opcode table (8D /r), and PUSH and POP pages (50+rd, 6A ib, 68 id, FF /6, 58+rd, 8F /0; the immediate is sign-extended to 64 bits, and 66 makes the operand 16 bits). */
	{ "leaq", 2, { X64F_M, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x8D, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "leal", 2, { X64F_M, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x8D, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "leaw", 2, { X64F_M, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x8D, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "pushq", 1, { X64F_R64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x50, 0x00, 0x00 }, X64_PLUS_R, 0, -1, -1 },
	{ "pushq", 1, { X64F_IMM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x6A, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "pushq", 1, { X64F_IMM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x68, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "pushq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xFF, 0x00, 0x00 }, 6, -1, 0, -1 },
	{ "popq", 1, { X64F_R64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x58, 0x00, 0x00 }, X64_PLUS_R, 0, -1, -1 },
	{ "popq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x8F, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "pushw", 1, { X64F_R16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0x50, 0x00, 0x00 }, X64_PLUS_R, 0, -1, -1 },
	{ "pushw", 1, { X64F_IMM8W, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0x6A, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "pushw", 1, { X64F_IMM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0x68, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "pushw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xFF, 0x00, 0x00 }, 6, -1, 0, -1 },
	{ "popw", 1, { X64F_R16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0x58, 0x00, 0x00 }, X64_PLUS_R, 0, -1, -1 },
	{ "popw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0x8F, 0x00, 0x00 }, 0, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 PUSH and POP instruction pages, Opcode tables (0F A0, 0F A8, 0F A1, 0F A9; 64-bit code has no push or pop of the other segment registers). */
	{ "pushq", 1, { X64F_FS, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xA0, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "popq", 1, { X64F_FS, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xA1, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "pushq", 1, { X64F_GS, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xA8, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "popq", 1, { X64F_GS, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xA9, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "pushw", 1, { X64F_FS, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xA0, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "popw", 1, { X64F_FS, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xA1, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "pushw", 1, { X64F_GS, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xA8, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "popw", 1, { X64F_GS, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xA9, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 ADD instruction page, Opcode table (80 /0 ib, 81 /0 iw/id, 83 /0 ib, 00, 01, 02, 03). */
	{ "addb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x80, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "addb", 2, { X64F_R8, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x00, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "addb", 2, { X64F_RM8, X64F_R8, X64F_NONE }, 0, 0x00, 0, 1, { 0x02, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "addw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "addw", 2, { X64F_IMM16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "addw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x01, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "addw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x03, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "addl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "addl", 2, { X64F_IMM32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "addl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x01, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "addl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x03, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "addq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "addq", 2, { X64F_IMM32, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x81, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "addq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x01, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "addq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x03, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 OR instruction page, Opcode table (80 /1 ib, 81 /1 iw/id, 83 /1 ib, 08, 09, 0A, 0B). */
	{ "orb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x80, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "orb", 2, { X64F_R8, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x08, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "orb", 2, { X64F_RM8, X64F_R8, X64F_NONE }, 0, 0x00, 0, 1, { 0x0A, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "orw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "orw", 2, { X64F_IMM16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "orw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x09, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "orw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x0B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "orl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "orl", 2, { X64F_IMM32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "orl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x09, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "orl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x0B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "orq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "orq", 2, { X64F_IMM32, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x81, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "orq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x09, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "orq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x0B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 AND instruction page, Opcode table (80 /4 ib, 81 /4 iw/id, 83 /4 ib, 20, 21, 22, 23). */
	{ "andb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x80, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "andb", 2, { X64F_R8, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x20, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "andb", 2, { X64F_RM8, X64F_R8, X64F_NONE }, 0, 0x00, 0, 1, { 0x22, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "andw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "andw", 2, { X64F_IMM16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "andw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x21, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "andw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x23, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "andl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "andl", 2, { X64F_IMM32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "andl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x21, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "andl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x23, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "andq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "andq", 2, { X64F_IMM32, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x81, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "andq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x21, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "andq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x23, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 SUB instruction page, Opcode table (80 /5 ib, 81 /5 iw/id, 83 /5 ib, 28, 29, 2A, 2B). */
	{ "subb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x80, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "subb", 2, { X64F_R8, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x28, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "subb", 2, { X64F_RM8, X64F_R8, X64F_NONE }, 0, 0x00, 0, 1, { 0x2A, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "subw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "subw", 2, { X64F_IMM16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "subw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x29, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "subw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x2B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "subl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "subl", 2, { X64F_IMM32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "subl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x29, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "subl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x2B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "subq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "subq", 2, { X64F_IMM32, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x81, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "subq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x29, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "subq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x2B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 XOR instruction page, Opcode table (80 /6 ib, 81 /6 iw/id, 83 /6 ib, 30, 31, 32, 33). */
	{ "xorb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x80, 0x00, 0x00 }, 6, -1, 1, 0 },
	{ "xorb", 2, { X64F_R8, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x30, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "xorb", 2, { X64F_RM8, X64F_R8, X64F_NONE }, 0, 0x00, 0, 1, { 0x32, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "xorw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 6, -1, 1, 0 },
	{ "xorw", 2, { X64F_IMM16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 6, -1, 1, 0 },
	{ "xorw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x31, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "xorw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x33, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "xorl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 6, -1, 1, 0 },
	{ "xorl", 2, { X64F_IMM32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 6, -1, 1, 0 },
	{ "xorl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x31, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "xorl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x33, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "xorq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 6, -1, 1, 0 },
	{ "xorq", 2, { X64F_IMM32, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x81, 0x00, 0x00 }, 6, -1, 1, 0 },
	{ "xorq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x31, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "xorq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x33, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 CMP instruction page, Opcode table (80 /7 ib, 81 /7 iw/id, 83 /7 ib, 38, 39, 3A, 3B). */
	{ "cmpb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x80, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "cmpb", 2, { X64F_R8, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x38, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "cmpb", 2, { X64F_RM8, X64F_R8, X64F_NONE }, 0, 0x00, 0, 1, { 0x3A, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cmpw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "cmpw", 2, { X64F_IMM16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "cmpw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x39, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "cmpw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x3B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cmpl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "cmpl", 2, { X64F_IMM32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "cmpl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x39, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "cmpl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x3B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cmpq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "cmpq", 2, { X64F_IMM32, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x81, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "cmpq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x39, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "cmpq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x3B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 ADC instruction page, Opcode table (14 ib, 15 iw/id, 80 /2 ib, 81 /2 iw/id, 83 /2 ib, 10, 11, 12, 13). */
	{ "adcb", 2, { X64F_IMM8U, X64F_AL, X64F_NONE }, 0, 0x00, 0, 1, { 0x14, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "adcb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x80, 0x00, 0x00 }, 2, -1, 1, 0 },
	{ "adcb", 2, { X64F_R8, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x10, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "adcb", 2, { X64F_RM8, X64F_R8, X64F_NONE }, 0, 0x00, 0, 1, { 0x12, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "adcw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 2, -1, 1, 0 },
	{ "adcw", 2, { X64F_IMM16, X64F_AX, X64F_NONE }, 2, 0x00, 0, 1, { 0x15, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "adcw", 2, { X64F_IMM16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 2, -1, 1, 0 },
	{ "adcw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x11, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "adcw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x13, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "adcl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 2, -1, 1, 0 },
	{ "adcl", 2, { X64F_IMM32, X64F_EAX, X64F_NONE }, 0, 0x00, 0, 1, { 0x15, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "adcl", 2, { X64F_IMM32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 2, -1, 1, 0 },
	{ "adcl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x11, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "adcl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x13, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "adcq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 2, -1, 1, 0 },
	{ "adcq", 2, { X64F_IMM32, X64F_RAX, X64F_NONE }, 0, 0x00, 1, 1, { 0x15, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "adcq", 2, { X64F_IMM32, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x81, 0x00, 0x00 }, 2, -1, 1, 0 },
	{ "adcq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x11, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "adcq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x13, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 SBB instruction page, Opcode table (1C ib, 1D iw/id, 80 /3 ib, 81 /3 iw/id, 83 /3 ib, 18, 19, 1A, 1B). */
	{ "sbbb", 2, { X64F_IMM8U, X64F_AL, X64F_NONE }, 0, 0x00, 0, 1, { 0x1C, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "sbbb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x80, 0x00, 0x00 }, 3, -1, 1, 0 },
	{ "sbbb", 2, { X64F_R8, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x18, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "sbbb", 2, { X64F_RM8, X64F_R8, X64F_NONE }, 0, 0x00, 0, 1, { 0x1A, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "sbbw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 3, -1, 1, 0 },
	{ "sbbw", 2, { X64F_IMM16, X64F_AX, X64F_NONE }, 2, 0x00, 0, 1, { 0x1D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "sbbw", 2, { X64F_IMM16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 3, -1, 1, 0 },
	{ "sbbw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x19, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "sbbw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x1B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "sbbl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 3, -1, 1, 0 },
	{ "sbbl", 2, { X64F_IMM32, X64F_EAX, X64F_NONE }, 0, 0x00, 0, 1, { 0x1D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "sbbl", 2, { X64F_IMM32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x81, 0x00, 0x00 }, 3, -1, 1, 0 },
	{ "sbbl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x19, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "sbbl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x1B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "sbbq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 3, -1, 1, 0 },
	{ "sbbq", 2, { X64F_IMM32, X64F_RAX, X64F_NONE }, 0, 0x00, 1, 1, { 0x1D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "sbbq", 2, { X64F_IMM32, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x81, 0x00, 0x00 }, 3, -1, 1, 0 },
	{ "sbbq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x19, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "sbbq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x1B, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 TEST instruction page, Opcode table (84 /r, 85 /r, F6 /0 ib, F7 /0 iw/id). */
	{ "testb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xF6, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "testb", 2, { X64F_R8, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x84, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "testw", 2, { X64F_IMM16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "testw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x85, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "testl", 2, { X64F_IMM32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "testl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x85, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "testq", 2, { X64F_IMM32, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xF7, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "testq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x85, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },

	/* The memory operand of TEST may be written first: the instruction treats its two operands alike. */
	{ "testb", 2, { X64F_RM8, X64F_R8, X64F_NONE }, 0, 0x00, 0, 1, { 0x84, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "testw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x85, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "testl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x85, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "testq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x85, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 IMUL instruction page, Opcode table (0F AF /r, 6B /r ib, 69 /r iw/id). */
	{ "imulw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xAF, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "imulw", 3, { X64F_IMM8W, X64F_RM16, X64F_R16 }, 2, 0x00, 0, 1, { 0x6B, 0x00, 0x00 }, X64_MODRM_REG, 2, 1, 0 },
	{ "imulw", 3, { X64F_IMM16, X64F_RM16, X64F_R16 }, 2, 0x00, 0, 1, { 0x69, 0x00, 0x00 }, X64_MODRM_REG, 2, 1, 0 },
	{ "imull", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xAF, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "imull", 3, { X64F_IMM8L, X64F_RM32, X64F_R32 }, 0, 0x00, 0, 1, { 0x6B, 0x00, 0x00 }, X64_MODRM_REG, 2, 1, 0 },
	{ "imull", 3, { X64F_IMM32, X64F_RM32, X64F_R32 }, 0, 0x00, 0, 1, { 0x69, 0x00, 0x00 }, X64_MODRM_REG, 2, 1, 0 },
	{ "imulq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xAF, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "imulq", 3, { X64F_IMM8, X64F_RM64, X64F_R64 }, 0, 0x00, 1, 1, { 0x6B, 0x00, 0x00 }, X64_MODRM_REG, 2, 1, 0 },
	{ "imulq", 3, { X64F_IMM32, X64F_RM64, X64F_R64 }, 0, 0x00, 1, 1, { 0x69, 0x00, 0x00 }, X64_MODRM_REG, 2, 1, 0 },

	/* With an immediate and one register, the register is both the factor and the product. */
	{ "imulw", 2, { X64F_IMM8W, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x6B, 0x00, 0x00 }, X64_MODRM_REG, 1, 1, 0 },
	{ "imulw", 2, { X64F_IMM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x69, 0x00, 0x00 }, X64_MODRM_REG, 1, 1, 0 },
	{ "imull", 2, { X64F_IMM8L, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x6B, 0x00, 0x00 }, X64_MODRM_REG, 1, 1, 0 },
	{ "imull", 2, { X64F_IMM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x69, 0x00, 0x00 }, X64_MODRM_REG, 1, 1, 0 },
	{ "imulq", 2, { X64F_IMM8, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x6B, 0x00, 0x00 }, X64_MODRM_REG, 1, 1, 0 },
	{ "imulq", 2, { X64F_IMM32, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x69, 0x00, 0x00 }, X64_MODRM_REG, 1, 1, 0 },

	/* Values referenced: [SDM2] Vol.2 IMUL instruction page, Opcode table (F6 /5, F7 /5: the accumulator times the operand, into %rdx and %rax). */
	{ "imulb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF6, 0x00, 0x00 }, 5, -1, 0, -1 },
	{ "imulw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 5, -1, 0, -1 },
	{ "imull", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 5, -1, 0, -1 },
	{ "imulq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xF7, 0x00, 0x00 }, 5, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 MUL instruction page, Opcode table (F6 /4, F7 /4). */
	{ "mulb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF6, 0x00, 0x00 }, 4, -1, 0, -1 },
	{ "mulw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 4, -1, 0, -1 },
	{ "mull", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 4, -1, 0, -1 },
	{ "mulq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xF7, 0x00, 0x00 }, 4, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 NEG and NOT instruction pages, Opcode tables (F6 /3, F7 /3, F6 /2, F7 /2). */
	{ "negb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF6, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "negw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "negl", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "negq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xF7, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "notb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF6, 0x00, 0x00 }, 2, -1, 0, -1 },
	{ "notw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 2, -1, 0, -1 },
	{ "notl", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 2, -1, 0, -1 },
	{ "notq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xF7, 0x00, 0x00 }, 2, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 SAL/SAR/SHL/SHR instruction page, Opcode table (C0 /n ib, C1 /n ib, D2 /n, D3 /n; SHL /4, SHR /5, SAR /7). */
	{ "shlb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xC0, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "shlb", 2, { X64F_CL, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD2, 0x00, 0x00 }, 4, -1, 1, -1 },
	{ "shlw", 2, { X64F_IMM8U, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "shlw", 2, { X64F_CL, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 4, -1, 1, -1 },
	{ "shll", 2, { X64F_IMM8U, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "shll", 2, { X64F_CL, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 4, -1, 1, -1 },
	{ "shlq", 2, { X64F_IMM8U, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xC1, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "shlq", 2, { X64F_CL, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD3, 0x00, 0x00 }, 4, -1, 1, -1 },
	{ "shrb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xC0, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "shrb", 2, { X64F_CL, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD2, 0x00, 0x00 }, 5, -1, 1, -1 },
	{ "shrw", 2, { X64F_IMM8U, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "shrw", 2, { X64F_CL, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 5, -1, 1, -1 },
	{ "shrl", 2, { X64F_IMM8U, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "shrl", 2, { X64F_CL, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 5, -1, 1, -1 },
	{ "shrq", 2, { X64F_IMM8U, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xC1, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "shrq", 2, { X64F_CL, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD3, 0x00, 0x00 }, 5, -1, 1, -1 },
	{ "sarb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xC0, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "sarb", 2, { X64F_CL, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD2, 0x00, 0x00 }, 7, -1, 1, -1 },
	{ "sarw", 2, { X64F_IMM8U, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "sarw", 2, { X64F_CL, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 7, -1, 1, -1 },
	{ "sarl", 2, { X64F_IMM8U, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "sarl", 2, { X64F_CL, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 7, -1, 1, -1 },
	{ "sarq", 2, { X64F_IMM8U, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xC1, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "sarq", 2, { X64F_CL, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD3, 0x00, 0x00 }, 7, -1, 1, -1 },

	/* A shift with one operand is by one (D0 /n, D1 /n). */
	{ "shlb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 4, -1, 0, -1 },
	{ "shlw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 4, -1, 0, -1 },
	{ "shll", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 4, -1, 0, -1 },
	{ "shlq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 4, -1, 0, -1 },
	{ "shrb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 5, -1, 0, -1 },
	{ "shrw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 5, -1, 0, -1 },
	{ "shrl", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 5, -1, 0, -1 },
	{ "shrq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 5, -1, 0, -1 },
	{ "sarb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 7, -1, 0, -1 },
	{ "sarw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 7, -1, 0, -1 },
	{ "sarl", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 7, -1, 0, -1 },
	{ "sarq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 7, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 RCL/RCR/ROL/ROR instruction page, Opcode table (D0 /n, D1 /n, C0 /n ib, C1 /n ib, D2 /n, D3 /n; ROL /0, ROR /1, RCL /2, RCR /3). */
	{ "rolb", 2, { X64F_ONE, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 0, -1, 1, -1 },
	{ "rolb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xC0, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "rolb", 2, { X64F_CL, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD2, 0x00, 0x00 }, 0, -1, 1, -1 },
	{ "rolb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "rolw", 2, { X64F_ONE, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 0, -1, 1, -1 },
	{ "rolw", 2, { X64F_IMM8U, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "rolw", 2, { X64F_CL, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 0, -1, 1, -1 },
	{ "rolw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "roll", 2, { X64F_ONE, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 0, -1, 1, -1 },
	{ "roll", 2, { X64F_IMM8U, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "roll", 2, { X64F_CL, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 0, -1, 1, -1 },
	{ "roll", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "rolq", 2, { X64F_ONE, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 0, -1, 1, -1 },
	{ "rolq", 2, { X64F_IMM8U, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xC1, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "rolq", 2, { X64F_CL, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD3, 0x00, 0x00 }, 0, -1, 1, -1 },
	{ "rolq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "rorb", 2, { X64F_ONE, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 1, -1, 1, -1 },
	{ "rorb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xC0, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "rorb", 2, { X64F_CL, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD2, 0x00, 0x00 }, 1, -1, 1, -1 },
	{ "rorb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 1, -1, 0, -1 },
	{ "rorw", 2, { X64F_ONE, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 1, -1, 1, -1 },
	{ "rorw", 2, { X64F_IMM8U, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "rorw", 2, { X64F_CL, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 1, -1, 1, -1 },
	{ "rorw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 1, -1, 0, -1 },
	{ "rorl", 2, { X64F_ONE, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 1, -1, 1, -1 },
	{ "rorl", 2, { X64F_IMM8U, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "rorl", 2, { X64F_CL, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 1, -1, 1, -1 },
	{ "rorl", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 1, -1, 0, -1 },
	{ "rorq", 2, { X64F_ONE, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 1, -1, 1, -1 },
	{ "rorq", 2, { X64F_IMM8U, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xC1, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "rorq", 2, { X64F_CL, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD3, 0x00, 0x00 }, 1, -1, 1, -1 },
	{ "rorq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 1, -1, 0, -1 },
	{ "rclb", 2, { X64F_ONE, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 2, -1, 1, -1 },
	{ "rclb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xC0, 0x00, 0x00 }, 2, -1, 1, 0 },
	{ "rclb", 2, { X64F_CL, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD2, 0x00, 0x00 }, 2, -1, 1, -1 },
	{ "rclb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 2, -1, 0, -1 },
	{ "rclw", 2, { X64F_ONE, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 2, -1, 1, -1 },
	{ "rclw", 2, { X64F_IMM8U, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 2, -1, 1, 0 },
	{ "rclw", 2, { X64F_CL, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 2, -1, 1, -1 },
	{ "rclw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 2, -1, 0, -1 },
	{ "rcll", 2, { X64F_ONE, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 2, -1, 1, -1 },
	{ "rcll", 2, { X64F_IMM8U, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 2, -1, 1, 0 },
	{ "rcll", 2, { X64F_CL, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 2, -1, 1, -1 },
	{ "rcll", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 2, -1, 0, -1 },
	{ "rclq", 2, { X64F_ONE, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 2, -1, 1, -1 },
	{ "rclq", 2, { X64F_IMM8U, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xC1, 0x00, 0x00 }, 2, -1, 1, 0 },
	{ "rclq", 2, { X64F_CL, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD3, 0x00, 0x00 }, 2, -1, 1, -1 },
	{ "rclq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 2, -1, 0, -1 },
	{ "rcrb", 2, { X64F_ONE, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 3, -1, 1, -1 },
	{ "rcrb", 2, { X64F_IMM8U, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xC0, 0x00, 0x00 }, 3, -1, 1, 0 },
	{ "rcrb", 2, { X64F_CL, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD2, 0x00, 0x00 }, 3, -1, 1, -1 },
	{ "rcrb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "rcrw", 2, { X64F_ONE, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 3, -1, 1, -1 },
	{ "rcrw", 2, { X64F_IMM8U, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 3, -1, 1, 0 },
	{ "rcrw", 2, { X64F_CL, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 3, -1, 1, -1 },
	{ "rcrw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "rcrl", 2, { X64F_ONE, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 3, -1, 1, -1 },
	{ "rcrl", 2, { X64F_IMM8U, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xC1, 0x00, 0x00 }, 3, -1, 1, 0 },
	{ "rcrl", 2, { X64F_CL, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD3, 0x00, 0x00 }, 3, -1, 1, -1 },
	{ "rcrl", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "rcrq", 2, { X64F_ONE, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 3, -1, 1, -1 },
	{ "rcrq", 2, { X64F_IMM8U, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xC1, 0x00, 0x00 }, 3, -1, 1, 0 },
	{ "rcrq", 2, { X64F_CL, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD3, 0x00, 0x00 }, 3, -1, 1, -1 },
	{ "rcrq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 3, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 SHLD and SHRD instruction pages, Opcode tables (0F A4 /r ib, 0F A5 /r, 0F AC /r ib, 0F AD /r); a count that is not written is %cl. */
	{ "shldw", 3, { X64F_IMM8U, X64F_R16, X64F_RM16 }, 2, 0x00, 0, 2, { 0x0F, 0xA4, 0x00 }, X64_MODRM_REG, 1, 2, 0 },
	{ "shldw", 3, { X64F_CL, X64F_R16, X64F_RM16 }, 2, 0x00, 0, 2, { 0x0F, 0xA5, 0x00 }, X64_MODRM_REG, 1, 2, -1 },
	{ "shldw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xA5, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "shldl", 3, { X64F_IMM8U, X64F_R32, X64F_RM32 }, 0, 0x00, 0, 2, { 0x0F, 0xA4, 0x00 }, X64_MODRM_REG, 1, 2, 0 },
	{ "shldl", 3, { X64F_CL, X64F_R32, X64F_RM32 }, 0, 0x00, 0, 2, { 0x0F, 0xA5, 0x00 }, X64_MODRM_REG, 1, 2, -1 },
	{ "shldl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xA5, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "shldq", 3, { X64F_IMM8U, X64F_R64, X64F_RM64 }, 0, 0x00, 1, 2, { 0x0F, 0xA4, 0x00 }, X64_MODRM_REG, 1, 2, 0 },
	{ "shldq", 3, { X64F_CL, X64F_R64, X64F_RM64 }, 0, 0x00, 1, 2, { 0x0F, 0xA5, 0x00 }, X64_MODRM_REG, 1, 2, -1 },
	{ "shldq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xA5, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "shrdw", 3, { X64F_IMM8U, X64F_R16, X64F_RM16 }, 2, 0x00, 0, 2, { 0x0F, 0xAC, 0x00 }, X64_MODRM_REG, 1, 2, 0 },
	{ "shrdw", 3, { X64F_CL, X64F_R16, X64F_RM16 }, 2, 0x00, 0, 2, { 0x0F, 0xAD, 0x00 }, X64_MODRM_REG, 1, 2, -1 },
	{ "shrdw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xAD, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "shrdl", 3, { X64F_IMM8U, X64F_R32, X64F_RM32 }, 0, 0x00, 0, 2, { 0x0F, 0xAC, 0x00 }, X64_MODRM_REG, 1, 2, 0 },
	{ "shrdl", 3, { X64F_CL, X64F_R32, X64F_RM32 }, 0, 0x00, 0, 2, { 0x0F, 0xAD, 0x00 }, X64_MODRM_REG, 1, 2, -1 },
	{ "shrdl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xAD, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "shrdq", 3, { X64F_IMM8U, X64F_R64, X64F_RM64 }, 0, 0x00, 1, 2, { 0x0F, 0xAC, 0x00 }, X64_MODRM_REG, 1, 2, 0 },
	{ "shrdq", 3, { X64F_CL, X64F_R64, X64F_RM64 }, 0, 0x00, 1, 2, { 0x0F, 0xAD, 0x00 }, X64_MODRM_REG, 1, 2, -1 },
	{ "shrdq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xAD, 0x00 }, X64_MODRM_REG, 0, 1, -1 },

	/* Values referenced: [SDM2] Vol.2 BT, BTS, BTR, BTC, BSF, BSR and BSWAP instruction pages, Opcode tables (0F BA /4, /5, /6 and /7 ib, 0F A3, AB, B3 and BB /r, 0F BC /r, 0F BD /r, 0F C8+rd). */
	{ "btw", 2, { X64F_IMM8U, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xBA, 0x00 }, 4, -1, 1, 0 },
	{ "btw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xA3, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "btl", 2, { X64F_IMM8U, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xBA, 0x00 }, 4, -1, 1, 0 },
	{ "btl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xA3, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "btq", 2, { X64F_IMM8U, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xBA, 0x00 }, 4, -1, 1, 0 },
	{ "btq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xA3, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "btsw", 2, { X64F_IMM8U, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xBA, 0x00 }, 5, -1, 1, 0 },
	{ "btsw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xAB, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "btsl", 2, { X64F_IMM8U, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xBA, 0x00 }, 5, -1, 1, 0 },
	{ "btsl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xAB, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "btsq", 2, { X64F_IMM8U, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xBA, 0x00 }, 5, -1, 1, 0 },
	{ "btsq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xAB, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "btrw", 2, { X64F_IMM8U, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xBA, 0x00 }, 6, -1, 1, 0 },
	{ "btrw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xB3, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "btrl", 2, { X64F_IMM8U, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xBA, 0x00 }, 6, -1, 1, 0 },
	{ "btrl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xB3, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "btrq", 2, { X64F_IMM8U, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xBA, 0x00 }, 6, -1, 1, 0 },
	{ "btrq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xB3, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "btcw", 2, { X64F_IMM8U, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xBA, 0x00 }, 7, -1, 1, 0 },
	{ "btcw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xBB, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "btcl", 2, { X64F_IMM8U, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xBA, 0x00 }, 7, -1, 1, 0 },
	{ "btcl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xBB, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "btcq", 2, { X64F_IMM8U, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xBA, 0x00 }, 7, -1, 1, 0 },
	{ "btcq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xBB, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "bsfw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xBC, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "bsfl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xBC, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "bsfq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xBC, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "bsrw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xBD, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "bsrl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xBD, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "bsrq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xBD, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "bswapl", 1, { X64F_R32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xC8, 0x00 }, X64_PLUS_R, 0, -1, -1 },
	{ "bswapq", 1, { X64F_R64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xC8, 0x00 }, X64_PLUS_R, 0, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 IDIV and DIV instruction pages, Opcode tables (F6 /7, F7 /7, F6 /6, F7 /6), and the CWD/CDQ/CQO (99) and CBW/CWDE/CDQE (98) pages. */
	{ "idivb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF6, 0x00, 0x00 }, 7, -1, 0, -1 },
	{ "idivw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 7, -1, 0, -1 },
	{ "idivl", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 7, -1, 0, -1 },
	{ "idivq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xF7, 0x00, 0x00 }, 7, -1, 0, -1 },
	{ "divb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF6, 0x00, 0x00 }, 6, -1, 0, -1 },
	{ "divw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 6, -1, 0, -1 },
	{ "divl", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF7, 0x00, 0x00 }, 6, -1, 0, -1 },
	{ "divq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xF7, 0x00, 0x00 }, 6, -1, 0, -1 },
	{ "cwtd", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0x99, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "cltd", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x99, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "cqto", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0x99, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "cbtw", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0x98, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "cwtl", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x98, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "cltq", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0x98, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 JMP, CALL, Jcc, SETcc, RET and LEAVE instruction pages, Opcode tables (E9 cd, FF /4, E8 cd, FF /2, 0F 80+cc cd, 0F 90+cc, C3, C2 iw, C9). */
	{ "jmp", 1, { X64F_REL32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xE9, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "jmp", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xFF, 0x00, 0x00 }, 4, -1, 0, -1 },
	{ "call", 1, { X64F_REL32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xE8, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "call", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xFF, 0x00, 0x00 }, 2, -1, 0, -1 },
	{ "j<cc>", 1, { X64F_REL32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x80, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "set<cc>", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x90, 0x00 }, 0, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 CMOVcc instruction page, Opcode table (0F 40+cc /r). */
	{ "cmov<cc>w", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0x40, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cmov<cc>l", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x40, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cmov<cc>q", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0x40, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	{ "ret", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xC3, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "ret", 1, { X64F_IMM16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xC2, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "retw", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xC3, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "retw", 1, { X64F_IMM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xC2, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "leave", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xC9, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },

	/*
	 * The branches that count or test %rcx have only a form with an 8-bit displacement.
	 *
	 * Values referenced: [SDM2] Vol.2 LOOP/LOOPcc and Jcc instruction pages, Opcode tables (E2 cb, E1 cb, E0 cb, E3 cb;
	 * the address-size prefix 67 makes jrcxz test %ecx, which is jecxz).
	 */
	{ "loop", 1, { X64F_REL8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xE2, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "loope", 1, { X64F_REL8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xE1, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "loopne", 1, { X64F_REL8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xE0, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "jrcxz", 1, { X64F_REL8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xE3, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "jecxz", 1, { X64F_REL8, X64F_NONE, X64F_NONE }, 0, 0x67, 0, 1, { 0xE3, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },

	/* Values referenced: [SDM2] Vol.2 CALL and JMP instruction pages, Opcode tables (FF /3 and FF /5: a far pointer in memory, whose offset is 32 bits wide, 16 with 66 and 64 with REX.W; 64-bit code has no far pointer in the instruction). */
	{ "lcallw", 1, { X64F_M, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xFF, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "lcalll", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xFF, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "lcallq", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xFF, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "ljmpw", 1, { X64F_M, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xFF, 0x00, 0x00 }, 5, -1, 0, -1 },
	{ "ljmpl", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xFF, 0x00, 0x00 }, 5, -1, 0, -1 },
	{ "ljmpq", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xFF, 0x00, 0x00 }, 5, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 ENTER instruction page, Opcode table (C8 iw ib: the size of the frame and then the nesting level, which AT&T syntax writes in the same order). */
	{ "enter", 2, { X64F_IMM16, X64F_IMM8U, X64F_NONE }, 0, 0x00, 0, 1, { 0xC8, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },

	/* Values referenced: [SDM2] Vol.2 SYSCALL, INT n, UD, PAUSE and NOP instruction pages, Opcode tables (0F 05, CD ib, 0F 0B, F3 90, 90, 0F 1F /0), and MFENCE (0F AE F0). */
	{ "syscall", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x05, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "int", 1, { X64F_IMM8U, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xCD, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "int3", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xCC, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "ud2", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x0B, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "pause", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0xF3, 0, 1, { 0x90, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "nop", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x90, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "nopw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0x1F, 0x00 }, 0, -1, 0, -1 },
	{ "nopl", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x1F, 0x00 }, 0, -1, 0, -1 },
	{ "nopq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0x1F, 0x00 }, 0, -1, 0, -1 },
	{ "mfence", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 3, { 0x0F, 0xAE, 0xF0 }, X64_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 CLC, STC and CMC instruction pages, Opcode tables (F8, F9, F5). */
	{ "clc", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF8, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "stc", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF9, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "cmc", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF5, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },

	/*
	 * Values referenced: [SDM2] Vol.2 CLI, STI, HLT, SFENCE and LFENCE instruction
	 * pages, Opcode tables (FA, FB, F4, 0F AE F8, 0F AE E8).
	 */
	{ "cli", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xFA, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "sti", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xFB, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "hlt", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xF4, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "sfence", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 3, { 0x0F, 0xAE, 0xF8 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "lfence", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 3, { 0x0F, 0xAE, 0xE8 }, X64_MODRM_NONE, -1, -1, -1 },

	/*
	 * Values referenced: [SDM2] Vol.2 CLD, STD, MOVS, STOS, LODS, CMPS and SCAS
	 * instruction pages, Opcode tables (FC, FD, A4/A5, AA/AB, AC/AD, A6/A7,
	 * AE/AF; 66 for the word forms, REX.W for the quadword forms).  The
	 * operands are implicit (%rsi, %rdi, %rax, %rcx), so the forms take none;
	 * those that are written are checked and taken away before a form is sought.
	 */
	{ "cld", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xFC, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "std", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xFD, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "movsb", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xA4, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "movsw", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xA5, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "movsl", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xA5, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "movsq", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xA5, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "stosb", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xAA, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "stosw", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xAB, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "stosl", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xAB, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "stosq", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xAB, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "lodsb", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xAC, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "lodsw", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xAD, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "lodsl", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xAD, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "lodsq", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xAD, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "cmpsb", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xA6, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "cmpsw", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xA7, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "cmpsl", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xA7, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "cmpsq", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xA7, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "scasb", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xAE, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "scasw", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xAF, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "scasl", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xAF, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "scasq", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xAF, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },

	/*
	 * The instructions of a kernel's entry and exit paths.
	 *
	 * Values referenced: [SDM2] Vol.2 SWAPGS, IRET, SYSRET, RET (far), PUSHF, POPF,
	 * RDMSR, WRMSR, LGDT/LIDT, LTR and MOVDQU instruction pages, Opcode tables
	 * (0F 01 F8, CF, 0F 07, CB, CA iw, 9C, 9D, 0F 32, 0F 30, 0F 01 /2, 0F 01 /3,
	 * 0F 00 /3, F3 0F 6F /r, F3 0F 7F /r; the returns are 32 bits wide, 16 with 66
	 * and 64 with REX.W, and pushf and popf 64 bits, 16 with 66).
	 */
	{ "swapgs", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 3, { 0x0F, 0x01, 0xF8 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "iretw", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xCF, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "iretl", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xCF, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "iretq", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xCF, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "sysretl", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x07, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "sysretq", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0x07, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "lretw", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xCB, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "lretw", 1, { X64F_IMM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xCA, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "lretl", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xCB, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "lretl", 1, { X64F_IMM16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xCA, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "lretq", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xCB, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "lretq", 1, { X64F_IMM16, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xCA, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "pushfw", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0x9C, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "pushfq", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x9C, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "popfw", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0x9D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "popfq", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x9D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "rdmsr", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x32, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "wrmsr", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x30, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "lgdt", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x01, 0x00 }, 2, -1, 0, -1 },
	{ "lidt", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x01, 0x00 }, 3, -1, 0, -1 },
	{ "ltr", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "movdqu", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x6F, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movdqu", 2, { X64F_XMM, X64F_XMM_M128, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x7F, 0x00 }, X64_MODRM_REG, 0, 1, -1 },

	/*
	 * The descriptor table registers, the task register and the machine status word, the fast system entry and exit, and the
	 * compacted and supervisor forms of XSAVE.
	 *
	 * Values referenced: [SDM2] Vol.2 SGDT, SIDT, SLDT, STR, LLDT, LMSW, SMSW, CLTS, SYSENTER, SYSEXIT, XRSTORS, XSAVEC and
	 * XSAVES instruction pages, Opcode tables (0F 01 /0, 0F 01 /1, 0F 00 /0, 0F 00 /1, 0F 00 /2, 0F 01 /6, 0F 01 /4, 0F 06,
	 * 0F 34, 0F 35, 0F C7 /3, 0F C7 /4, 0F C7 /5; a store to memory is always 16 bits wide and takes no 66 prefix).
	 */
	{ "sgdt", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x01, 0x00 }, 0, -1, 0, -1 },
	{ "sidt", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x01, 0x00 }, 1, -1, 0, -1 },
	{ "lldt", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x00, 0x00 }, 2, -1, 0, -1 },
	{ "lmsw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x01, 0x00 }, 6, -1, 0, -1 },
	{ "sldtw", 1, { X64F_R16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "sldtw", 1, { X64F_M16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "sldtl", 1, { X64F_R32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "sldtq", 1, { X64F_R64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "strw", 1, { X64F_R16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0x00, 0x00 }, 1, -1, 0, -1 },
	{ "strw", 1, { X64F_M16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x00, 0x00 }, 1, -1, 0, -1 },
	{ "strl", 1, { X64F_R32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x00, 0x00 }, 1, -1, 0, -1 },
	{ "strq", 1, { X64F_R64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0x00, 0x00 }, 1, -1, 0, -1 },
	{ "smsww", 1, { X64F_R16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0x01, 0x00 }, 4, -1, 0, -1 },
	{ "smsww", 1, { X64F_M16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x01, 0x00 }, 4, -1, 0, -1 },
	{ "smswl", 1, { X64F_R32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x01, 0x00 }, 4, -1, 0, -1 },
	{ "smswq", 1, { X64F_R64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0x01, 0x00 }, 4, -1, 0, -1 },
	{ "clts", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x06, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "sysenter", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x34, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "sysexitl", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x35, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "sysexitq", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0x35, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "xrstors", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xC7, 0x00 }, 3, -1, 0, -1 },
	{ "xrstors64", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xC7, 0x00 }, 3, -1, 0, -1 },
	{ "xsavec", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xC7, 0x00 }, 4, -1, 0, -1 },
	{ "xsavec64", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xC7, 0x00 }, 4, -1, 0, -1 },
	{ "xsaves", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xC7, 0x00 }, 5, -1, 0, -1 },
	{ "xsaves64", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xC7, 0x00 }, 5, -1, 0, -1 },

	/*
	 * The instructions a kernel's C code writes in its inline assembly.
	 *
	 * Values referenced: [SDM2] Vol.2 WBINVD, FINIT/FNINIT, FSTSW/FNSTSW, FXSAVE, FXRSTOR, XSAVE,
	 * XRSTOR, XSAVEOPT, XSETBV, RDRAND, IN, OUT, INS, OUTS, INVLPG, CLFLUSH, MONITOR, MWAIT and MOV
	 * (debug registers) instruction pages, Opcode tables (0F 09, DB E3, DD /7, DF E0, 0F AE /0, /1,
	 * /4, /5, /6 with REX.W for the 64 forms, 0F 01 D1, 0F C7 /6, E4 ib, E5 ib, EC, ED, E6 ib,
	 * E7 ib, EE, EF, 6C, 6D, 6E, 6F, 0F 01 /7, 0F AE /7, 0F 01 C8, 0F 01 C9, 0F 21 /r, 0F 23 /r).
	 */
	{ "wbinvd", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x09, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "fninit", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0xDB, 0xE3, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "fnstsw", 1, { X64F_AX, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0xDF, 0xE0, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "fnstsw", 1, { X64F_M16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDD, 0x00, 0x00 }, 7, -1, 0, -1 },
	{ "fxsave", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xAE, 0x00 }, 0, -1, 0, -1 },
	{ "fxrstor", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xAE, 0x00 }, 1, -1, 0, -1 },
	{ "xsave", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xAE, 0x00 }, 4, -1, 0, -1 },
	{ "xrstor", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xAE, 0x00 }, 5, -1, 0, -1 },
	{ "xsaveopt", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xAE, 0x00 }, 6, -1, 0, -1 },
	{ "fxsave64", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xAE, 0x00 }, 0, -1, 0, -1 },
	{ "fxrstor64", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xAE, 0x00 }, 1, -1, 0, -1 },
	{ "xsave64", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xAE, 0x00 }, 4, -1, 0, -1 },
	{ "xrstor64", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xAE, 0x00 }, 5, -1, 0, -1 },
	{ "xsaveopt64", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xAE, 0x00 }, 6, -1, 0, -1 },
	{ "xsetbv", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 3, { 0x0F, 0x01, 0xD1 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "rdrand", 1, { X64F_R16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xC7, 0x00 }, 6, -1, 0, -1 },
	{ "rdrand", 1, { X64F_R32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xC7, 0x00 }, 6, -1, 0, -1 },
	{ "rdrand", 1, { X64F_R64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xC7, 0x00 }, 6, -1, 0, -1 },
	{ "rdrandw", 1, { X64F_R16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xC7, 0x00 }, 6, -1, 0, -1 },
	{ "rdrandl", 1, { X64F_R32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xC7, 0x00 }, 6, -1, 0, -1 },
	{ "rdrandq", 1, { X64F_R64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xC7, 0x00 }, 6, -1, 0, -1 },
	{ "inb", 2, { X64F_IMM8U, X64F_AL, X64F_NONE }, 0, 0x00, 0, 1, { 0xE4, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "inb", 2, { X64F_DX, X64F_AL, X64F_NONE }, 0, 0x00, 0, 1, { 0xEC, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "inw", 2, { X64F_IMM8U, X64F_AX, X64F_NONE }, 2, 0x00, 0, 1, { 0xE5, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "inw", 2, { X64F_DX, X64F_AX, X64F_NONE }, 2, 0x00, 0, 1, { 0xED, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "inl", 2, { X64F_IMM8U, X64F_EAX, X64F_NONE }, 0, 0x00, 0, 1, { 0xE5, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "inl", 2, { X64F_DX, X64F_EAX, X64F_NONE }, 0, 0x00, 0, 1, { 0xED, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "outb", 2, { X64F_AL, X64F_IMM8U, X64F_NONE }, 0, 0x00, 0, 1, { 0xE6, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 1 },
	{ "outb", 2, { X64F_AL, X64F_DX, X64F_NONE }, 0, 0x00, 0, 1, { 0xEE, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "outw", 2, { X64F_AX, X64F_IMM8U, X64F_NONE }, 2, 0x00, 0, 1, { 0xE7, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 1 },
	{ "outw", 2, { X64F_AX, X64F_DX, X64F_NONE }, 2, 0x00, 0, 1, { 0xEF, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "outl", 2, { X64F_EAX, X64F_IMM8U, X64F_NONE }, 0, 0x00, 0, 1, { 0xE7, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 1 },
	{ "outl", 2, { X64F_EAX, X64F_DX, X64F_NONE }, 0, 0x00, 0, 1, { 0xEF, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },

	/* The accumulator of IN and OUT may be left out: the size letter names it. */
	{ "inb", 1, { X64F_IMM8U, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xE4, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "inb", 1, { X64F_DX, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xEC, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "inw", 1, { X64F_IMM8U, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xE5, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "inw", 1, { X64F_DX, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xED, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "inl", 1, { X64F_IMM8U, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xE5, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "inl", 1, { X64F_DX, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xED, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "outb", 1, { X64F_IMM8U, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xE6, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "outb", 1, { X64F_DX, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xEE, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "outw", 1, { X64F_IMM8U, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xE7, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "outw", 1, { X64F_DX, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xEF, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "outl", 1, { X64F_IMM8U, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xE7, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "outl", 1, { X64F_DX, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xEF, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },

	{ "insb", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x6C, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "insw", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0x6D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "insl", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x6D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "outsb", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x6E, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "outsw", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0x6F, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "outsl", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x6F, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "invlpg", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x01, 0x00 }, 7, -1, 0, -1 },
	{ "clflush", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xAE, 0x00 }, 7, -1, 0, -1 },
	{ "monitor", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 3, { 0x0F, 0x01, 0xC8 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "mwait", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 3, { 0x0F, 0x01, 0xC9 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "movq", 2, { X64F_DR, X64F_R64, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x21, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movq", 2, { X64F_R64, X64F_DR, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x23, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "mov", 2, { X64F_DR, X64F_R64, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x21, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "mov", 2, { X64F_R64, X64F_DR, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x23, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 LDMXCSR and STMXCSR instruction pages, Opcode tables (0F AE /2, 0F AE /3; the operand is a 32-bit memory location). */
	{ "ldmxcsr", 1, { X64F_M32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xAE, 0x00 }, 2, -1, 0, -1 },
	{ "stmxcsr", 1, { X64F_M32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xAE, 0x00 }, 3, -1, 0, -1 },

	/*
	 * Values referenced: [SDM2] Vol.2 MOV (control registers) instruction page,
	 * Opcode table (0F 20 /r, 0F 22 /r; in 64-bit mode the operand is a 64-bit
	 * register, and %cr8 is written with REX.R).  The size is that of the
	 * register, so mov without a suffix is the same instruction.
	 */
	{ "movq", 2, { X64F_CR, X64F_R64, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x20, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movq", 2, { X64F_R64, X64F_CR, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x22, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "mov", 2, { X64F_CR, X64F_R64, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x20, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "mov", 2, { X64F_R64, X64F_CR, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x22, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/*
	 * Values referenced: [SDM2] Vol.2 MOV instruction page, Opcode table (8C /r
	 * stores a segment register, 8E /r loads one; a load or a store to memory is
	 * always 16 bits wide and takes no 66 prefix, REX.W widens the register).
	 */
	{ "movw", 2, { X64F_RM16, X64F_SREG_LOAD, X64F_NONE }, 0, 0x00, 0, 1, { 0x8E, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movl", 2, { X64F_R32, X64F_SREG_LOAD, X64F_NONE }, 0, 0x00, 0, 1, { 0x8E, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movq", 2, { X64F_R64, X64F_SREG_LOAD, X64F_NONE }, 0, 0x00, 1, 1, { 0x8E, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movw", 2, { X64F_SREG, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x8C, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movw", 2, { X64F_SREG, X64F_M16, X64F_NONE }, 0, 0x00, 0, 1, { 0x8C, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movl", 2, { X64F_SREG, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x8C, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movq", 2, { X64F_SREG, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x8C, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },

	/*
	 * Values referenced: [SDM2] Vol.2 POPCNT, TZCNT and LZCNT instruction pages, Opcode tables (F3 0F B8 /r, F3 0F BC /r and
	 * F3 0F BD /r; the F3 stands between 66 and REX).
	 */
	{ "popcntw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0xF3, 0, 2, { 0x0F, 0xB8, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "popcntl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0xB8, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "popcntq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0xF3, 1, 2, { 0x0F, 0xB8, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "tzcntw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0xF3, 0, 2, { 0x0F, 0xBC, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "tzcntl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0xBC, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "tzcntq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0xF3, 1, 2, { 0x0F, 0xBC, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "lzcntw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0xF3, 0, 2, { 0x0F, 0xBD, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "lzcntl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0xBD, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "lzcntq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0xF3, 1, 2, { 0x0F, 0xBD, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/*
	 * Values referenced: [SDM2] Vol.2 PREFETCHh, PREFETCHW and CLFLUSHOPT instruction pages, Opcode tables (0F 18 /0 to /3,
	 * 0F 0D /1, 66 0F AE /7), and [AMD3] Vol.3 PREFETCH page (0F 0D /0); 0F 0D /2 is PREFETCHWT1.
	 */
	{ "prefetchnta", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x18, 0x00 }, 0, -1, 0, -1 },
	{ "prefetcht0", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x18, 0x00 }, 1, -1, 0, -1 },
	{ "prefetcht1", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x18, 0x00 }, 2, -1, 0, -1 },
	{ "prefetcht2", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x18, 0x00 }, 3, -1, 0, -1 },
	{ "prefetch", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x0D, 0x00 }, 0, -1, 0, -1 },
	{ "prefetchw", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x0D, 0x00 }, 1, -1, 0, -1 },
	{ "prefetchwt1", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x0D, 0x00 }, 2, -1, 0, -1 },
	{ "clflushopt", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0xAE, 0x00 }, 7, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 CRC32 instruction page, Opcode table (F2 0F 38 F0 /r, F2 0F 38 F1 /r; the letter is the size of the source, and the sum is in 32 or 64 bits). */
	{ "crc32b", 2, { X64F_RM8, X64F_R32, X64F_NONE }, 0, 0xF2, 0, 3, { 0x0F, 0x38, 0xF0 }, X64_MODRM_REG, 1, 0, -1 },
	{ "crc32b", 2, { X64F_RM8, X64F_R64, X64F_NONE }, 0, 0xF2, 1, 3, { 0x0F, 0x38, 0xF0 }, X64_MODRM_REG, 1, 0, -1 },
	{ "crc32w", 2, { X64F_RM16, X64F_R32, X64F_NONE }, 2, 0xF2, 0, 3, { 0x0F, 0x38, 0xF1 }, X64_MODRM_REG, 1, 0, -1 },
	{ "crc32l", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0xF2, 0, 3, { 0x0F, 0x38, 0xF1 }, X64_MODRM_REG, 1, 0, -1 },
	{ "crc32q", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0xF2, 1, 3, { 0x0F, 0x38, 0xF1 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 MOVBE instruction page, Opcode table (0F 38 F0 /r, 0F 38 F1 /r; one operand is memory). */
	{ "movbew", 2, { X64F_M16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 3, { 0x0F, 0x38, 0xF0 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movbew", 2, { X64F_R16, X64F_M16, X64F_NONE }, 2, 0x00, 0, 3, { 0x0F, 0x38, 0xF1 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movbel", 2, { X64F_M32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 3, { 0x0F, 0x38, 0xF0 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movbel", 2, { X64F_R32, X64F_M32, X64F_NONE }, 0, 0x00, 0, 3, { 0x0F, 0x38, 0xF1 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movbeq", 2, { X64F_M64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 3, { 0x0F, 0x38, 0xF0 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movbeq", 2, { X64F_R64, X64F_M64, X64F_NONE }, 0, 0x00, 1, 3, { 0x0F, 0x38, 0xF1 }, X64_MODRM_REG, 0, 1, -1 },

	/*
	 * Values referenced: [SDM2] Vol.2 LAR, LSL, VERR and VERW instruction pages, Opcode tables (0F 02 /r, 0F 03 /r, 0F 00 /4,
	 * 0F 00 /5).  The selector is 16 bits wide, and a register that holds it may be written in the size of the other.
	 */
	{ "larw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0x02, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "larl", 2, { X64F_RM16, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x02, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "larl", 2, { X64F_R32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x02, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "larq", 2, { X64F_RM16, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0x02, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "larq", 2, { X64F_R64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0x02, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "lslw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0x03, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "lsll", 2, { X64F_RM16, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x03, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "lsll", 2, { X64F_R32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x03, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "lslq", 2, { X64F_RM16, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0x03, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "lslq", 2, { X64F_R64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0x03, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "verr", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x00, 0x00 }, 4, -1, 0, -1 },
	{ "verw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x00, 0x00 }, 5, -1, 0, -1 },

	/*
	 * Values referenced: [SDM2] Vol.2 ENDBR64, ENDBR32, RDTSCP, LAHF, SAHF, XLAT, EMMS, INVD and WAIT instruction pages, Opcode
	 * tables (F3 0F 1E FA, F3 0F 1E FB, 0F 01 F9, 9F, 9E, D7, 0F 77, 0F 08, 9B).
	 */
	{ "endbr64", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0xF3, 0, 3, { 0x0F, 0x1E, 0xFA }, X64_MODRM_NONE, -1, -1, -1 },
	{ "endbr32", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0xF3, 0, 3, { 0x0F, 0x1E, 0xFB }, X64_MODRM_NONE, -1, -1, -1 },
	{ "rdtscp", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 3, { 0x0F, 0x01, 0xF9 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "lahf", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x9F, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "sahf", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x9E, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "xlat", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD7, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "emms", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x77, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "invd", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x08, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "fwait", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0x9B, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 INC and DEC instruction pages, Opcode tables (FE /0, FF /0, FE /1, FF /1). */
	{ "incb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xFE, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "incw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xFF, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "incl", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xFF, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "incq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xFF, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "decb", 1, { X64F_RM8, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xFE, 0x00, 0x00 }, 1, -1, 0, -1 },
	{ "decw", 1, { X64F_RM16, X64F_NONE, X64F_NONE }, 2, 0x00, 0, 1, { 0xFF, 0x00, 0x00 }, 1, -1, 0, -1 },
	{ "decl", 1, { X64F_RM32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xFF, 0x00, 0x00 }, 1, -1, 0, -1 },
	{ "decq", 1, { X64F_RM64, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 1, { 0xFF, 0x00, 0x00 }, 1, -1, 0, -1 },

	/*
	 * Values referenced: [SDM2] Vol.2 CPUID, RDTSC and XGETBV instruction
	 * pages, Opcode tables (0F A2, 0F 31, 0F 01 D0).
	 */
	{ "cpuid", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xA2, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "rdtsc", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x31, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "xgetbv", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 3, { 0x0F, 0x01, 0xD0 }, X64_MODRM_NONE, -1, -1, -1 },

	/* Values referenced: [SDM2] Vol.2 XCHG, XADD and CMPXCHG instruction pages, Opcode tables (86 /r, 87 /r, 0F C0 /r, 0F C1 /r, 0F B0 /r, 0F B1 /r). */
	{ "xchgb", 2, { X64F_R8, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0x86, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "xchgw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x87, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "xchgl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x87, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "xchgq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x87, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "xchgb", 2, { X64F_RM8, X64F_R8, X64F_NONE }, 0, 0x00, 0, 1, { 0x86, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "xchgw", 2, { X64F_RM16, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x87, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "xchgl", 2, { X64F_RM32, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x87, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "xchgq", 2, { X64F_RM64, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x87, 0x00, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "xaddb", 2, { X64F_R8, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xC0, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "xaddw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xC1, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "xaddl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xC1, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "xaddq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xC1, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "cmpxchgb", 2, { X64F_R8, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xB0, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "cmpxchgw", 2, { X64F_R16, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 2, { 0x0F, 0xB1, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "cmpxchgl", 2, { X64F_R32, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xB1, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "cmpxchgq", 2, { X64F_R64, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xB1, 0x00 }, X64_MODRM_REG, 0, 1, -1 },

	/* Values referenced: [SDM2] Vol.2 CMPXCHG8B/CMPXCHG16B instruction page, Opcode table (0F C7 /1, with REX.W for 16 bytes). */
	{ "cmpxchg8b", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0xC7, 0x00 }, 1, -1, 0, -1 },
	{ "cmpxchg16b", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 1, 2, { 0x0F, 0xC7, 0x00 }, 1, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 MOVSS, MOVSD, MOVAPS instruction pages, Opcode tables (F3 0F 10/11, F2 0F 10/11, 0F 28/29). */
	{ "movss", 2, { X64F_XMM_M32, X64F_XMM, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x10, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movss", 2, { X64F_XMM, X64F_XMM_M32, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x11, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movsd", 2, { X64F_XMM_M64, X64F_XMM, X64F_NONE }, 0, 0xF2, 0, 2, { 0x0F, 0x10, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movsd", 2, { X64F_XMM, X64F_XMM_M64, X64F_NONE }, 0, 0xF2, 0, 2, { 0x0F, 0x11, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movaps", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x28, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movaps", 2, { X64F_XMM, X64F_XMM_M128, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x29, 0x00 }, X64_MODRM_REG, 0, 1, -1 },

	/* Values referenced: [SDM2] Vol.2 MOVUPS, MOVUPD, MOVAPD and MOVDQA instruction pages, Opcode tables (0F 10/11, 66 0F 10/11, 66 0F 28/29, 66 0F 6F/7F). */
	{ "movups", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x10, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movups", 2, { X64F_XMM, X64F_XMM_M128, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x11, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movupd", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0x10, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movupd", 2, { X64F_XMM, X64F_XMM_M128, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0x11, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movapd", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0x28, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movapd", 2, { X64F_XMM, X64F_XMM_M128, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0x29, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movdqa", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0x6F, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movdqa", 2, { X64F_XMM, X64F_XMM_M128, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0x7F, 0x00 }, X64_MODRM_REG, 0, 1, -1 },

	/*
	 * Values referenced: [SDM2] Vol.2 MOVD/MOVQ instruction page (66 0F 6E /r and 66 0F 7E /r; with REX.W the operand is
	 * 64 bits).  The 32-bit forms come first, so that a memory operand is 32 bits wide.
	 */
	{ "movd", 2, { X64F_RM32, X64F_XMM, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0x6E, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movd", 2, { X64F_RM64, X64F_XMM, X64F_NONE }, 0, 0x66, 1, 2, { 0x0F, 0x6E, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "movd", 2, { X64F_XMM, X64F_RM32, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0x7E, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movd", 2, { X64F_XMM, X64F_RM64, X64F_NONE }, 0, 0x66, 1, 2, { 0x0F, 0x7E, 0x00 }, X64_MODRM_REG, 0, 1, -1 },

	/* Values referenced: [SDM2] Vol.2 ADDSS/ADDSD, SUBSS/SUBSD, MULSS/MULSD, DIVSS/DIVSD instruction pages, Opcode tables (0F 58, 0F 5C, 0F 59, 0F 5E with F3 or F2). */
	{ "addss", 2, { X64F_XMM_M32, X64F_XMM, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x58, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "addsd", 2, { X64F_XMM_M64, X64F_XMM, X64F_NONE }, 0, 0xF2, 0, 2, { 0x0F, 0x58, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	/* Values referenced: [SDM2] Vol.2 SQRTSS and SQRTSD instruction pages, Opcode tables (F3 0F 51 /r, F2 0F 51 /r). */
	{ "sqrtss", 2, { X64F_XMM_M32, X64F_XMM, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x51, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "sqrtsd", 2, { X64F_XMM_M64, X64F_XMM, X64F_NONE }, 0, 0xF2, 0, 2, { 0x0F, 0x51, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "subss", 2, { X64F_XMM_M32, X64F_XMM, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x5C, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "subsd", 2, { X64F_XMM_M64, X64F_XMM, X64F_NONE }, 0, 0xF2, 0, 2, { 0x0F, 0x5C, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "mulss", 2, { X64F_XMM_M32, X64F_XMM, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x59, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "mulsd", 2, { X64F_XMM_M64, X64F_XMM, X64F_NONE }, 0, 0xF2, 0, 2, { 0x0F, 0x59, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "divss", 2, { X64F_XMM_M32, X64F_XMM, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x5E, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "divsd", 2, { X64F_XMM_M64, X64F_XMM, X64F_NONE }, 0, 0xF2, 0, 2, { 0x0F, 0x5E, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 UCOMISS, UCOMISD and XORPS instruction pages, Opcode tables (0F 2E, 66 0F 2E, 0F 57). */
	{ "ucomiss", 2, { X64F_XMM_M32, X64F_XMM, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x2E, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "ucomisd", 2, { X64F_XMM_M64, X64F_XMM, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0x2E, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "xorps", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x57, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 ANDPS, ANDPD, ANDNPS, ANDNPD, ORPS, ORPD and XORPD instruction pages, Opcode tables (0F 54, 0F 55, 0F 56, 66 0F 57). */
	{ "andps", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x54, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "andpd", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0x54, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "andnps", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x55, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "andnpd", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0x55, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "orps", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0x00, 0, 2, { 0x0F, 0x56, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "orpd", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0x56, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "xorpd", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0x57, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 CVTSI2SS, CVTSI2SD, CVTTSS2SI, CVTTSD2SI, CVTSS2SD, CVTSD2SS instruction pages, Opcode tables (F3/F2 0F 2A, F3/F2 0F 2C, F3 0F 5A, F2 0F 5A). */
	{ "cvtsi2ssl", 2, { X64F_RM32, X64F_XMM, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x2A, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cvtsi2ssq", 2, { X64F_RM64, X64F_XMM, X64F_NONE }, 0, 0xF3, 1, 2, { 0x0F, 0x2A, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cvtsi2sdl", 2, { X64F_RM32, X64F_XMM, X64F_NONE }, 0, 0xF2, 0, 2, { 0x0F, 0x2A, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cvtsi2sdq", 2, { X64F_RM64, X64F_XMM, X64F_NONE }, 0, 0xF2, 1, 2, { 0x0F, 0x2A, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cvttss2sil", 2, { X64F_XMM_M32, X64F_R32, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x2C, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cvttss2siq", 2, { X64F_XMM_M32, X64F_R64, X64F_NONE }, 0, 0xF3, 1, 2, { 0x0F, 0x2C, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cvttsd2sil", 2, { X64F_XMM_M64, X64F_R32, X64F_NONE }, 0, 0xF2, 0, 2, { 0x0F, 0x2C, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cvttsd2siq", 2, { X64F_XMM_M64, X64F_R64, X64F_NONE }, 0, 0xF2, 1, 2, { 0x0F, 0x2C, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cvtss2sd", 2, { X64F_XMM_M32, X64F_XMM, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x5A, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "cvtsd2ss", 2, { X64F_XMM_M64, X64F_XMM, X64F_NONE }, 0, 0xF2, 0, 2, { 0x0F, 0x5A, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 FLD, FST/FSTP, FILD, FIST/FISTP instruction pages, Opcode tables (D9 /0, DD /0, DB /5, D9 /3, DD /3, DB /7, DB /0, DF /5, DB /3, DF /7, DF /0, DF /3, D9 C0+i, DD D8+i). */
	{ "flds", 1, { X64F_M32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD9, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "fldl", 1, { X64F_M64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDD, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "fldt", 1, { X64F_M80, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDB, 0x00, 0x00 }, 5, -1, 0, -1 },
	{ "fld", 1, { X64F_STI, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0xD9, 0xC0, 0x00 }, X64_PLUS_I, 0, -1, -1 },
	{ "fstps", 1, { X64F_M32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD9, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "fstpl", 1, { X64F_M64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDD, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "fstpt", 1, { X64F_M80, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDB, 0x00, 0x00 }, 7, -1, 0, -1 },
	{ "fstp", 1, { X64F_STI, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0xDD, 0xD8, 0x00 }, X64_PLUS_I, 0, -1, -1 },
	{ "filds", 1, { X64F_M16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDF, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "fildl", 1, { X64F_M32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDB, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "fildq", 1, { X64F_M64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDF, 0x00, 0x00 }, 5, -1, 0, -1 },
	{ "fistps", 1, { X64F_M16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDF, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "fistpl", 1, { X64F_M32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDB, 0x00, 0x00 }, 3, -1, 0, -1 },
	{ "fistpq", 1, { X64F_M64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDF, 0x00, 0x00 }, 7, -1, 0, -1 },

	/* Values referenced: [SDM2] Vol.2 FADD/FADDP/FIADD, FSUB, FMUL, FDIV, FCHS, FUCOMI/FUCOMIP, FNSTCW, FLDCW instruction pages, Opcode tables (D8 C0+i, D8 E0+i, D8 C8+i, D8 F0+i, D9 E0, DF E8+i, D9 /7, D9 /5, and with memory D8 and DC /0, /4, /1 and /6). */
	{ "fadd", 2, { X64F_STI, X64F_ST0, X64F_NONE }, 0, 0x00, 0, 2, { 0xD8, 0xC0, 0x00 }, X64_PLUS_I, 0, -1, -1 },
	{ "fsub", 2, { X64F_STI, X64F_ST0, X64F_NONE }, 0, 0x00, 0, 2, { 0xD8, 0xE0, 0x00 }, X64_PLUS_I, 0, -1, -1 },
	{ "fmul", 2, { X64F_STI, X64F_ST0, X64F_NONE }, 0, 0x00, 0, 2, { 0xD8, 0xC8, 0x00 }, X64_PLUS_I, 0, -1, -1 },
	{ "fdiv", 2, { X64F_STI, X64F_ST0, X64F_NONE }, 0, 0x00, 0, 2, { 0xD8, 0xF0, 0x00 }, X64_PLUS_I, 0, -1, -1 },
	{ "fadds", 1, { X64F_M32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD8, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "faddl", 1, { X64F_M64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDC, 0x00, 0x00 }, 0, -1, 0, -1 },
	{ "fsubs", 1, { X64F_M32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD8, 0x00, 0x00 }, 4, -1, 0, -1 },
	{ "fsubl", 1, { X64F_M64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDC, 0x00, 0x00 }, 4, -1, 0, -1 },
	{ "fmuls", 1, { X64F_M32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD8, 0x00, 0x00 }, 1, -1, 0, -1 },
	{ "fmull", 1, { X64F_M64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDC, 0x00, 0x00 }, 1, -1, 0, -1 },
	{ "fdivs", 1, { X64F_M32, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD8, 0x00, 0x00 }, 6, -1, 0, -1 },
	{ "fdivl", 1, { X64F_M64, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xDC, 0x00, 0x00 }, 6, -1, 0, -1 },
	{ "fchs", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0xD9, 0xE0, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "fucomip", 2, { X64F_STI, X64F_ST0, X64F_NONE }, 0, 0x00, 0, 2, { 0xDF, 0xE8, 0x00 }, X64_PLUS_I, 0, -1, -1 },
	{ "fnstcw", 1, { X64F_M16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD9, 0x00, 0x00 }, 7, -1, 0, -1 },
	{ "fldcw", 1, { X64F_M16, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD9, 0x00, 0x00 }, 5, -1, 0, -1 },
	/* Values referenced: [SDM2] Vol.2 FNSTENV, FLDENV and FNCLEX instruction pages, Opcode tables (D9 /6, D9 /4, DB E2). */
	{ "fnstenv", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD9, 0x00, 0x00 }, 6, -1, 0, -1 },
	{ "fldenv", 1, { X64F_M, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 1, { 0xD9, 0x00, 0x00 }, 4, -1, 0, -1 },
	{ "fnclex", 0, { X64F_NONE, X64F_NONE, X64F_NONE }, 0, 0x00, 0, 2, { 0xDB, 0xE2, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },

	/* The terminating row. */
	{ NULL, 0, { 0, 0, 0 }, 0, 0, 0, 0, { 0, 0, 0 }, 0, 0, 0, 0 }
};

/*
 * The forms written with a VEX prefix instead of the mandatory prefix, REX and
 * escape bytes.  The mandatory prefix and the escape bytes of a row give the pp
 * and map fields; a YMM operand sets VEX.L.  vvvv is unused (1111).
 *
 * Values referenced: [SDM2] Vol.2 2.3 "Intel Advanced Vector Extensions (Intel AVX)"
 * (2.3.5, Figure 2-9) and the MOVDQU/VMOVDQU instruction page (VEX.128.F3.0F.WIG 6F /r,
 * VEX.128.F3.0F.WIG 7F /r, VEX.256.F3.0F.WIG 6F /r, VEX.256.F3.0F.WIG 7F /r).
 */
static const struct x64_form x64_vex_forms[] = {
	{ "vmovdqu", 2, { X64F_XMM_M128, X64F_XMM, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x6F, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "vmovdqu", 2, { X64F_XMM, X64F_XMM_M128, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x7F, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "vmovdqu", 2, { X64F_YMM_M256, X64F_YMM, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x6F, 0x00 }, X64_MODRM_REG, 1, 0, -1 },
	{ "vmovdqu", 2, { X64F_YMM, X64F_YMM_M256, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x7F, 0x00 }, X64_MODRM_REG, 0, 1, -1 },

	/* The terminating row. */
	{ NULL, 0, { 0, 0, 0 }, 0, 0, 0, 0, { 0, 0, 0 }, 0, 0, 0, 0 }
};

/*
 * The shorter encodings of instructions that x64_forms also has: the forms of the accumulator, a shift by one, and the
 * exchange with the accumulator.  The 8-bit immediates of the arithmetic are here once more, before the forms of the
 * accumulator, because they are shorter still.
 *
 * The table is searched before x64_forms, so every instruction has the shortest encoding, however its mnemonic is
 * spelled.
 *
 * Values referenced: [SDM2] Vol.2 ADD, OR, AND, SUB, XOR, CMP and TEST instruction pages, Opcode tables (04 ib, 05 iw/id,
 * 0C, 0D, 24, 25, 2C, 2D, 34, 35, 3C, 3D, A8 and A9; 83 /n ib), SAL/SAR/SHL/SHR (D0 /n, D1 /n) and XCHG
 * (90+rd, 87 /r).  Between memory and an XMM register MOVQ is 66 0F D6 /r and F3 0F 7E /r, without the REX.W of the
 * forms 6E and 7E.
 */
static const struct x64_form x64_short_forms[] = {
	{ "addb", 2, { X64F_IMM8U, X64F_AL, X64F_NONE }, 0, 0x00, 0, 1, { 0x04, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "addw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "addw", 2, { X64F_IMM16, X64F_AX, X64F_NONE }, 2, 0x00, 0, 1, { 0x05, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "addl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "addl", 2, { X64F_IMM32, X64F_EAX, X64F_NONE }, 0, 0x00, 0, 1, { 0x05, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "addq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 0, -1, 1, 0 },
	{ "addq", 2, { X64F_IMM32, X64F_RAX, X64F_NONE }, 0, 0x00, 1, 1, { 0x05, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "orb", 2, { X64F_IMM8U, X64F_AL, X64F_NONE }, 0, 0x00, 0, 1, { 0x0C, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "orw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "orw", 2, { X64F_IMM16, X64F_AX, X64F_NONE }, 2, 0x00, 0, 1, { 0x0D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "orl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "orl", 2, { X64F_IMM32, X64F_EAX, X64F_NONE }, 0, 0x00, 0, 1, { 0x0D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "orq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 1, -1, 1, 0 },
	{ "orq", 2, { X64F_IMM32, X64F_RAX, X64F_NONE }, 0, 0x00, 1, 1, { 0x0D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "andb", 2, { X64F_IMM8U, X64F_AL, X64F_NONE }, 0, 0x00, 0, 1, { 0x24, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "andw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "andw", 2, { X64F_IMM16, X64F_AX, X64F_NONE }, 2, 0x00, 0, 1, { 0x25, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "andl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "andl", 2, { X64F_IMM32, X64F_EAX, X64F_NONE }, 0, 0x00, 0, 1, { 0x25, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "andq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 4, -1, 1, 0 },
	{ "andq", 2, { X64F_IMM32, X64F_RAX, X64F_NONE }, 0, 0x00, 1, 1, { 0x25, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "subb", 2, { X64F_IMM8U, X64F_AL, X64F_NONE }, 0, 0x00, 0, 1, { 0x2C, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "subw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "subw", 2, { X64F_IMM16, X64F_AX, X64F_NONE }, 2, 0x00, 0, 1, { 0x2D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "subl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "subl", 2, { X64F_IMM32, X64F_EAX, X64F_NONE }, 0, 0x00, 0, 1, { 0x2D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "subq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 5, -1, 1, 0 },
	{ "subq", 2, { X64F_IMM32, X64F_RAX, X64F_NONE }, 0, 0x00, 1, 1, { 0x2D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "xorb", 2, { X64F_IMM8U, X64F_AL, X64F_NONE }, 0, 0x00, 0, 1, { 0x34, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "xorw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 6, -1, 1, 0 },
	{ "xorw", 2, { X64F_IMM16, X64F_AX, X64F_NONE }, 2, 0x00, 0, 1, { 0x35, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "xorl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 6, -1, 1, 0 },
	{ "xorl", 2, { X64F_IMM32, X64F_EAX, X64F_NONE }, 0, 0x00, 0, 1, { 0x35, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "xorq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 6, -1, 1, 0 },
	{ "xorq", 2, { X64F_IMM32, X64F_RAX, X64F_NONE }, 0, 0x00, 1, 1, { 0x35, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "cmpb", 2, { X64F_IMM8U, X64F_AL, X64F_NONE }, 0, 0x00, 0, 1, { 0x3C, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "cmpw", 2, { X64F_IMM8W, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "cmpw", 2, { X64F_IMM16, X64F_AX, X64F_NONE }, 2, 0x00, 0, 1, { 0x3D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "cmpl", 2, { X64F_IMM8L, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0x83, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "cmpl", 2, { X64F_IMM32, X64F_EAX, X64F_NONE }, 0, 0x00, 0, 1, { 0x3D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "cmpq", 2, { X64F_IMM8, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0x83, 0x00, 0x00 }, 7, -1, 1, 0 },
	{ "cmpq", 2, { X64F_IMM32, X64F_RAX, X64F_NONE }, 0, 0x00, 1, 1, { 0x3D, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "testb", 2, { X64F_IMM8U, X64F_AL, X64F_NONE }, 0, 0x00, 0, 1, { 0xA8, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "testw", 2, { X64F_IMM16, X64F_AX, X64F_NONE }, 2, 0x00, 0, 1, { 0xA9, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "testl", 2, { X64F_IMM32, X64F_EAX, X64F_NONE }, 0, 0x00, 0, 1, { 0xA9, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "testq", 2, { X64F_IMM32, X64F_RAX, X64F_NONE }, 0, 0x00, 1, 1, { 0xA9, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, 0 },
	{ "shlb", 2, { X64F_ONE, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 4, -1, 1, -1 },
	{ "shlw", 2, { X64F_ONE, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 4, -1, 1, -1 },
	{ "shll", 2, { X64F_ONE, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 4, -1, 1, -1 },
	{ "shlq", 2, { X64F_ONE, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 4, -1, 1, -1 },
	{ "shrb", 2, { X64F_ONE, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 5, -1, 1, -1 },
	{ "shrw", 2, { X64F_ONE, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 5, -1, 1, -1 },
	{ "shrl", 2, { X64F_ONE, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 5, -1, 1, -1 },
	{ "shrq", 2, { X64F_ONE, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 5, -1, 1, -1 },
	{ "sarb", 2, { X64F_ONE, X64F_RM8, X64F_NONE }, 0, 0x00, 0, 1, { 0xD0, 0x00, 0x00 }, 7, -1, 1, -1 },
	{ "sarw", 2, { X64F_ONE, X64F_RM16, X64F_NONE }, 2, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 7, -1, 1, -1 },
	{ "sarl", 2, { X64F_ONE, X64F_RM32, X64F_NONE }, 0, 0x00, 0, 1, { 0xD1, 0x00, 0x00 }, 7, -1, 1, -1 },
	{ "sarq", 2, { X64F_ONE, X64F_RM64, X64F_NONE }, 0, 0x00, 1, 1, { 0xD1, 0x00, 0x00 }, 7, -1, 1, -1 },
	{ "movq", 2, { X64F_XMM, X64F_M64, X64F_NONE }, 0, 0x66, 0, 2, { 0x0F, 0xD6, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "movq", 2, { X64F_M64, X64F_XMM, X64F_NONE }, 0, 0xF3, 0, 2, { 0x0F, 0x7E, 0x00 }, X64_MODRM_REG, 1, 0, -1 },

	/* The exchange of %eax with itself clears the upper half of %rax, which 90 (the no-operation) would not do. */
	{ "xchgl", 2, { X64F_EAX, X64F_EAX, X64F_NONE }, 0, 0x00, 0, 1, { 0x87, 0x00, 0x00 }, X64_MODRM_REG, 0, 1, -1 },
	{ "xchgq", 2, { X64F_RAX, X64F_RAX, X64F_NONE }, 0, 0x00, 0, 1, { 0x90, 0x00, 0x00 }, X64_MODRM_NONE, -1, -1, -1 },
	{ "xchgw", 2, { X64F_AX, X64F_R16, X64F_NONE }, 2, 0x00, 0, 1, { 0x90, 0x00, 0x00 }, X64_PLUS_R, 1, -1, -1 },
	{ "xchgw", 2, { X64F_R16, X64F_AX, X64F_NONE }, 2, 0x00, 0, 1, { 0x90, 0x00, 0x00 }, X64_PLUS_R, 0, -1, -1 },
	{ "xchgl", 2, { X64F_EAX, X64F_R32, X64F_NONE }, 0, 0x00, 0, 1, { 0x90, 0x00, 0x00 }, X64_PLUS_R, 1, -1, -1 },
	{ "xchgl", 2, { X64F_R32, X64F_EAX, X64F_NONE }, 0, 0x00, 0, 1, { 0x90, 0x00, 0x00 }, X64_PLUS_R, 0, -1, -1 },
	{ "xchgq", 2, { X64F_RAX, X64F_R64, X64F_NONE }, 0, 0x00, 1, 1, { 0x90, 0x00, 0x00 }, X64_PLUS_R, 1, -1, -1 },
	{ "xchgq", 2, { X64F_R64, X64F_RAX, X64F_NONE }, 0, 0x00, 1, 1, { 0x90, 0x00, 0x00 }, X64_PLUS_R, 0, -1, -1 },

	/* The terminating row. */
	{ NULL, 0, { 0, 0, 0 }, 0, 0, 0, 0, { 0, 0, 0 }, 0, 0, 0, 0 }
};

/*
 * The form tables in the order they are searched: the shorter encodings come first.  The one at X64_VEX_TABLE takes a
 * VEX prefix.
 */
#define X64_VEX_TABLE	2
static const struct x64_form *const x64_form_tables[] = {
	x64_short_forms, x64_forms, x64_vex_forms, NULL
};

/*
 * The spellings that name an instruction of the forms with a size letter more or less, or by another name.
 *
 * An instruction with one size in 64-bit code may be written with the letter
 * of that size, the far calls, jumps and returns and the system returns without
 * a letter are 32 bits wide, and pushf and popf without one are 64 bits wide.
 * An x87 integer of 64 bits has the letters ll beside q.  loopz and loopnz are
 * loope and loopne, and the sign extensions of the accumulator and movsxd have
 * the names of the manual beside those of AT&T syntax.
 */
static const struct x64_mnemonic_alias x64_mnemonic_aliases[] = {
	{ "callq", "call" },
	{ "jmpq", "jmp" },
	{ "retq", "ret" },
	{ "leaveq", "leave" },
	{ "iret", "iretl" },
	{ "lret", "lretl" },
	{ "lcall", "lcalll" },
	{ "ljmp", "ljmpl" },
	{ "sysret", "sysretl" },
	{ "sysexit", "sysexitl" },
	{ "pushf", "pushfq" },
	{ "popf", "popfq" },
	{ "ltrw", "ltr" },
	{ "lgdtq", "lgdt" },
	{ "lidtq", "lidt" },
	{ "sgdtq", "sgdt" },
	{ "sidtq", "sidt" },
	{ "lldtw", "lldt" },
	{ "lmsww", "lmsw" },
	{ "loopz", "loope" },
	{ "loopnz", "loopne" },
	{ "cbw", "cbtw" },
	{ "cwde", "cwtl" },
	{ "cdqe", "cltq" },
	{ "cwd", "cwtd" },
	{ "cdq", "cltd" },
	{ "cqo", "cqto" },
	{ "movsxd", "movslq" },
	{ "fxsaveq", "fxsave64" },
	{ "fxrstorq", "fxrstor64" },
	{ "xsaveq", "xsave64" },
	{ "xrstorq", "xrstor64" },
	{ "xsaveoptq", "xsaveopt64" },
	{ "fildll", "fildq" },
	{ "fistpll", "fistpq" },
	{ "fldcww", "fldcw" },
	{ "fnstcww", "fnstcw" },
	{ "fnstsww", "fnstsw" },
	{ "xlatb", "xlat" },
	{ "wait", "fwait" },
	{ "verrw", "verr" },
	{ "verww", "verw" },

	/* The terminating row. */
	{ NULL, NULL }
};

/*
 * The condition names and aliases of j<cc>, set<cc> and cmov<cc>, with the tttn field they put in the opcode.
 *
 * Values referenced: [SDM2] Vol.2 Appendix B.1.4.7 "Condition Test (tttn) Field Encodings" (Table B-10) and the
 * Jcc instruction page, which lists each condition under its names (JAE/JNB/JNC, JE/JZ, JP/JPE, ...).
 */
static const struct x64_condition_name x64_condition_aliases[] = {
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
 * The register names the parser knows and the id and size of each.
 *
 * Values referenced: [SDM1] Vol.1 3.4.1.1 "General-Purpose Registers in 64-Bit Mode" (Table 3-2) for the
 * names of the 8-, 16-, 32- and 64-bit forms, and 10.2.1 for the sixteen XMM registers; [SDM3] Vol.3A
 * 2.5 "Control Registers" for CR0, CR2, CR3, CR4 and CR8.
 */
static const struct x64_register_name x64_register_names[] = {
	/* The 64-bit general registers; the spl, bpl, sil and dil bytes need a REX prefix. */
	{ "rax", X64_RAX, 8, 0 },
	{ "rcx", X64_RCX, 8, 0 },
	{ "rdx", X64_RDX, 8, 0 },
	{ "rbx", X64_RBX, 8, 0 },
	{ "rsp", X64_RSP, 8, 0 },
	{ "rbp", X64_RBP, 8, 0 },
	{ "rsi", X64_RSI, 8, 0 },
	{ "rdi", X64_RDI, 8, 0 },
	{ "r8", X64_R8, 8, 0 },
	{ "r9", X64_R9, 8, 0 },
	{ "r10", X64_R10, 8, 0 },
	{ "r11", X64_R11, 8, 0 },
	{ "r12", X64_R12, 8, 0 },
	{ "r13", X64_R13, 8, 0 },
	{ "r14", X64_R14, 8, 0 },
	{ "r15", X64_R15, 8, 0 },

	/* The 32-bit general registers; the spl, bpl, sil and dil bytes need a REX prefix. */
	{ "eax", X64_RAX, 4, 0 },
	{ "ecx", X64_RCX, 4, 0 },
	{ "edx", X64_RDX, 4, 0 },
	{ "ebx", X64_RBX, 4, 0 },
	{ "esp", X64_RSP, 4, 0 },
	{ "ebp", X64_RBP, 4, 0 },
	{ "esi", X64_RSI, 4, 0 },
	{ "edi", X64_RDI, 4, 0 },
	{ "r8d", X64_R8, 4, 0 },
	{ "r9d", X64_R9, 4, 0 },
	{ "r10d", X64_R10, 4, 0 },
	{ "r11d", X64_R11, 4, 0 },
	{ "r12d", X64_R12, 4, 0 },
	{ "r13d", X64_R13, 4, 0 },
	{ "r14d", X64_R14, 4, 0 },
	{ "r15d", X64_R15, 4, 0 },

	/* The 16-bit general registers; the spl, bpl, sil and dil bytes need a REX prefix. */
	{ "ax", X64_RAX, 2, 0 },
	{ "cx", X64_RCX, 2, 0 },
	{ "dx", X64_RDX, 2, 0 },
	{ "bx", X64_RBX, 2, 0 },
	{ "sp", X64_RSP, 2, 0 },
	{ "bp", X64_RBP, 2, 0 },
	{ "si", X64_RSI, 2, 0 },
	{ "di", X64_RDI, 2, 0 },
	{ "r8w", X64_R8, 2, 0 },
	{ "r9w", X64_R9, 2, 0 },
	{ "r10w", X64_R10, 2, 0 },
	{ "r11w", X64_R11, 2, 0 },
	{ "r12w", X64_R12, 2, 0 },
	{ "r13w", X64_R13, 2, 0 },
	{ "r14w", X64_R14, 2, 0 },
	{ "r15w", X64_R15, 2, 0 },

	/* The 8-bit general registers; the spl, bpl, sil and dil bytes need a REX prefix. */
	{ "al", X64_RAX, 1, 0 },
	{ "cl", X64_RCX, 1, 0 },
	{ "dl", X64_RDX, 1, 0 },
	{ "bl", X64_RBX, 1, 0 },
	{ "spl", X64_RSP, 1, 1 },
	{ "bpl", X64_RBP, 1, 1 },
	{ "sil", X64_RSI, 1, 1 },
	{ "dil", X64_RDI, 1, 1 },
	{ "r8b", X64_R8, 1, 0 },
	{ "r9b", X64_R9, 1, 0 },
	{ "r10b", X64_R10, 1, 0 },
	{ "r11b", X64_R11, 1, 0 },
	{ "r12b", X64_R12, 1, 0 },
	{ "r13b", X64_R13, 1, 0 },
	{ "r14b", X64_R14, 1, 0 },
	{ "r15b", X64_R15, 1, 0 },

	/* The second bytes of the first four registers, which an instruction with a REX prefix cannot name. */
	{ "ah", X64_AH, 1, 0 },
	{ "ch", X64_CH, 1, 0 },
	{ "dh", X64_DH, 1, 0 },
	{ "bh", X64_BH, 1, 0 },

	/* The XMM registers. */
	{ "xmm0", X64_XMM0, 16, 0 },
	{ "xmm1", X64_XMM1, 16, 0 },
	{ "xmm2", X64_XMM2, 16, 0 },
	{ "xmm3", X64_XMM3, 16, 0 },
	{ "xmm4", X64_XMM4, 16, 0 },
	{ "xmm5", X64_XMM5, 16, 0 },
	{ "xmm6", X64_XMM6, 16, 0 },
	{ "xmm7", X64_XMM7, 16, 0 },
	{ "xmm8", X64_XMM8, 16, 0 },
	{ "xmm9", X64_XMM9, 16, 0 },
	{ "xmm10", X64_XMM10, 16, 0 },
	{ "xmm11", X64_XMM11, 16, 0 },
	{ "xmm12", X64_XMM12, 16, 0 },
	{ "xmm13", X64_XMM13, 16, 0 },
	{ "xmm14", X64_XMM14, 16, 0 },
	{ "xmm15", X64_XMM15, 16, 0 },

	/* The YMM registers: the XMM registers at their full 256 bits, with the same numbers. */
	{ "ymm0", X64_XMM0, 32, 0 },
	{ "ymm1", X64_XMM1, 32, 0 },
	{ "ymm2", X64_XMM2, 32, 0 },
	{ "ymm3", X64_XMM3, 32, 0 },
	{ "ymm4", X64_XMM4, 32, 0 },
	{ "ymm5", X64_XMM5, 32, 0 },
	{ "ymm6", X64_XMM6, 32, 0 },
	{ "ymm7", X64_XMM7, 32, 0 },
	{ "ymm8", X64_XMM8, 32, 0 },
	{ "ymm9", X64_XMM9, 32, 0 },
	{ "ymm10", X64_XMM10, 32, 0 },
	{ "ymm11", X64_XMM11, 32, 0 },
	{ "ymm12", X64_XMM12, 32, 0 },
	{ "ymm13", X64_XMM13, 32, 0 },
	{ "ymm14", X64_XMM14, 32, 0 },
	{ "ymm15", X64_XMM15, 32, 0 },

	/* The control registers a system program reads and writes. */
	{ "cr0", X64_CR0, 8, 0 },
	{ "cr2", X64_CR2, 8, 0 },
	{ "cr3", X64_CR3, 8, 0 },
	{ "cr4", X64_CR4, 8, 0 },
	{ "cr8", X64_CR8, 8, 0 },

	/* The debug registers; dr4 and dr5 stand for dr6 and dr7 while CR4.DE is clear. */
	{ "dr0", X64_DR_BASE + 0U, 8, 0 },
	{ "dr1", X64_DR_BASE + 1U, 8, 0 },
	{ "dr2", X64_DR_BASE + 2U, 8, 0 },
	{ "dr3", X64_DR_BASE + 3U, 8, 0 },
	{ "dr4", X64_DR_BASE + 4U, 8, 0 },
	{ "dr5", X64_DR_BASE + 5U, 8, 0 },
	{ "dr6", X64_DR_BASE + 6U, 8, 0 },
	{ "dr7", X64_DR7, 8, 0 },

	/* The instruction pointer, which only a memory operand's base may be; %eip wraps the address to 32 bits. */
	{ "rip", X64_RIP, 8, 0 },
	{ "eip", X64_RIP, 4, 0 },

	/* The terminating row. */
	{ NULL, CG_REG_NONE, 0, 0 }
};

/*
 * The names of the relocation modifiers written after '@'.
 *
 * Values referenced: the names of the x86_64 relocation types of [X64] 4.4.1 (PLT32, GOTPCREL) and of [TLS] 4
 * (TPOFF32, GOTTPOFF, TLSGD, TLSLD, DTPOFF32).
 */
static const struct x64_modifier_name x64_modifier_names[] = {
	{ "plt", X64_MODIFIER_PLT },
	{ "gotpcrel", X64_MODIFIER_GOTPCREL },
	{ "tpoff", X64_MODIFIER_TPOFF },
	{ "gottpoff", X64_MODIFIER_GOTTPOFF },
	{ "tlsgd", X64_MODIFIER_TLSGD },
	{ "tlsld", X64_MODIFIER_TLSLD },
	{ "dtpoff", X64_MODIFIER_DTPOFF },

	/* The terminating row. */
	{ NULL, 0 }
};

/*
 * The segment registers, in the order of their hardware numbers.
 */
static const char *const x64_segment_names[] = {
	"es", "cs", "ss", "ds", "fs", "gs", NULL
};

/*
 * What an override of each segment register is in a parsed operand, in the order of the names above.
 */
static const unsigned x64_segment_overrides[] = {
	X64_SEGMENT_ES, X64_SEGMENT_CS, X64_SEGMENT_SS, X64_SEGMENT_DS, X64_SEGMENT_FS, X64_SEGMENT_GS
};

/*
 * The string instructions, which take the size letters b, w, l and q (ins and outs have no form with q).
 *
 * Values referenced: [SDM2] Vol.2 MOVS, CMPS, LODS, STOS, SCAS, INS and OUTS instruction pages: the registers of the
 * operands, that the segment of the source may be overridden and that of the destination may not.  cmps compares the
 * source with the destination, so AT&T order writes the destination first.  In 64-bit code only an override of %fs or
 * %gs changes the address ([SDM1] Vol.1 3.4.2.1 "Segment Registers in 64-Bit Mode"); the others are written all the same.
 */
static const struct x64_string_instruction x64_string_instructions[] = {
	{ "movs", { X64_STRING_SOURCE, X64_STRING_DESTINATION } },
	{ "cmps", { X64_STRING_DESTINATION, X64_STRING_SOURCE } },
	{ "lods", { X64_STRING_SOURCE, X64_STRING_ACCUMULATOR } },
	{ "stos", { X64_STRING_ACCUMULATOR, X64_STRING_DESTINATION } },
	{ "scas", { X64_STRING_DESTINATION, X64_STRING_ACCUMULATOR } },
	{ "ins", { X64_STRING_PORT, X64_STRING_DESTINATION } },
	{ "outs", { X64_STRING_SOURCE, X64_STRING_PORT } },

	/* The terminating row. */
	{ NULL, { 0, 0 } }
};

/*
 * The instructions that may be written without their size letter, and what tells the size then.
 *
 * A push or pop of anything but a general register is 64 bits wide, the default of 64-bit code, the system registers are
 * stored to memory in 16 bits, and the test of a bit of memory with an immediate number is of 32 bits.
 */
static const struct x64_sized_instruction x64_sized_instructions[] = {
	{ "mov", X64_SIZE_ANY, '\0' },
	{ "add", X64_SIZE_ANY, '\0' },
	{ "or", X64_SIZE_ANY, '\0' },
	{ "adc", X64_SIZE_ANY, '\0' },
	{ "sbb", X64_SIZE_ANY, '\0' },
	{ "and", X64_SIZE_ANY, '\0' },
	{ "sub", X64_SIZE_ANY, '\0' },
	{ "xor", X64_SIZE_ANY, '\0' },
	{ "cmp", X64_SIZE_ANY, '\0' },
	{ "test", X64_SIZE_ANY, '\0' },
	{ "neg", X64_SIZE_ANY, '\0' },
	{ "not", X64_SIZE_ANY, '\0' },
	{ "mul", X64_SIZE_ANY, '\0' },
	{ "imul", X64_SIZE_ANY, '\0' },
	{ "div", X64_SIZE_ANY, '\0' },
	{ "idiv", X64_SIZE_ANY, '\0' },
	{ "inc", X64_SIZE_ANY, '\0' },
	{ "dec", X64_SIZE_ANY, '\0' },
	{ "lea", X64_SIZE_ANY, '\0' },
	{ "xchg", X64_SIZE_ANY, '\0' },
	{ "xadd", X64_SIZE_ANY, '\0' },
	{ "cmpxchg", X64_SIZE_ANY, '\0' },
	{ "bt", X64_SIZE_ANY, 'l' },
	{ "bts", X64_SIZE_ANY, 'l' },
	{ "btr", X64_SIZE_ANY, 'l' },
	{ "btc", X64_SIZE_ANY, 'l' },
	{ "bsf", X64_SIZE_ANY, '\0' },
	{ "bsr", X64_SIZE_ANY, '\0' },
	{ "bswap", X64_SIZE_ANY, '\0' },
	{ "cmov<cc>", X64_SIZE_ANY, '\0' },
	{ "push", X64_SIZE_ANY, 'q' },
	{ "pop", X64_SIZE_ANY, 'q' },
	{ "sldt", X64_SIZE_ANY, 'w' },
	{ "str", X64_SIZE_ANY, 'w' },
	{ "smsw", X64_SIZE_ANY, 'w' },
	{ "shl", X64_SIZE_DESTINATION, '\0' },
	{ "shr", X64_SIZE_DESTINATION, '\0' },
	{ "sar", X64_SIZE_DESTINATION, '\0' },
	{ "rol", X64_SIZE_DESTINATION, '\0' },
	{ "ror", X64_SIZE_DESTINATION, '\0' },
	{ "rcl", X64_SIZE_DESTINATION, '\0' },
	{ "rcr", X64_SIZE_DESTINATION, '\0' },
	{ "shld", X64_SIZE_ANY, '\0' },
	{ "shrd", X64_SIZE_ANY, '\0' },
	{ "in", X64_SIZE_IN, '\0' },
	{ "out", X64_SIZE_OUT, '\0' },
	{ "popcnt", X64_SIZE_ANY, '\0' },
	{ "tzcnt", X64_SIZE_ANY, '\0' },
	{ "lzcnt", X64_SIZE_ANY, '\0' },
	{ "movbe", X64_SIZE_ANY, '\0' },
	{ "lar", X64_SIZE_ANY, '\0' },
	{ "lsl", X64_SIZE_ANY, '\0' },
	{ "crc32", X64_SIZE_OUT, '\0' },

	/* The terminating row. */
	{ NULL, 0, '\0' }
};

/*
 * The names that begin with j and are not a condition's jump.
 */
static const char *const x64_plain_jumps[] = {
	"jmp", "jrcxz", "jecxz", NULL
};

/*
 * The assembler part of x86_64.
 */
const struct as_target_ops x64_as_target_ops = {
	&zc_target_x86_64,
	"#",
	x64_as_instruction,
	x64_as_apply_fixup,
	x64_as_modifier,
	x64_as_directive,
	x64_as_data_reloc,
	x64_as_fill_code,
	1,
	x64_as_fill_code_at,
	x64_as_is_tls_reloc
};

static const struct x64_register_name *x64_register_lookup(const char *text, size_t length);
static int x64_condition_lookup(const char *text, unsigned *code);
static int x64_is_gpr(cg_reg reg);
static int x64_is_xmm(cg_reg reg);
static int x64_is_control(cg_reg reg);
static int x64_is_memory(const struct x64_asm_operand *operand);
static int x64_is_symbolic(const struct as_expr *expr);
static int x64_mnemonic_known(const char *mnemonic);
static int x64_lock_allowed(const struct x64_form *form, const struct x64_asm_inst *inst);
static int x64_repeat_allowed(const struct x64_form *form);
static const char *x64_note_prefix(struct x64_asm_inst *inst, unsigned prefix);
static const char *x64_check_prefixes(const struct x64_form *form, const struct x64_asm_inst *inst, unsigned segment_prefix, int is_vex, int *address_prefix);
static const struct x64_string_instruction *x64_string_lookup(const char *mnemonic, char *letter);
static int x64_imply_string_operands(struct x64_asm_inst *inst, char *base, unsigned *segment_prefix, int *address_prefix, const char **message);
static const char *x64_check_string_operand(const struct x64_asm_operand *operand, unsigned role);
static const char *x64_check_addresses(const struct x64_form *form, const struct x64_asm_inst *inst);
static unsigned x64_segment_prefix(unsigned segment);
static int x64_is_port(const struct x64_asm_operand *operand);
static unsigned x64_prefix_word(const char *word);
static const char *x64_fold_word(const char *written, char *lowered, size_t size);
static int x64_is_segment_prefix(unsigned prefix);
static int x64_form_matches(const struct x64_form *form, const struct x64_asm_inst *inst);
static unsigned x64_immediate_size(unsigned form_operand);
static void x64_add_fixup(struct x64_encoded *out, unsigned offset, unsigned size, int pc_relative, uint32_t type, const struct as_expr *expr);
static int x64_displacement_type(const struct as_expr *expr, int rip_relative, uint32_t *type);
static int x64_emit_immediate(struct x64_encoded *body, const struct x64_form *form, const struct x64_asm_inst *inst);
static const char *x64_error_message(int code);
static int x64_parse_register(struct as_ctx *ctx, struct as_lexer *lex, const char *name, struct x64_asm_operand *operand);
static int x64_parse_memory(struct as_ctx *ctx, struct as_lexer *lex, struct x64_asm_operand *operand);
static int x64_parse_address_registers(struct as_ctx *ctx, struct as_lexer *lex, struct x64_asm_operand *operand);
static int x64_read_register_token(struct as_ctx *ctx, struct as_lexer *lex, const struct x64_register_name **entry);
static int x64_names_equal_folded(const char *written, const char *lower);
static int x64_name_listed(const char *name, const char *const *list);
static const struct x64_form *x64_find_form(const struct x64_asm_inst *inst, const char *mnemonic, int *is_vex);
static const struct x64_sized_instruction *x64_sized_lookup(const char *mnemonic);
static char x64_size_letter(const struct x64_sized_instruction *sized, const struct x64_asm_inst *inst);
static void x64_put_vex(struct x64_encoded *out, const struct x64_form *form, unsigned rex);
static int x64_operand_matches(const struct x64_asm_operand *operand, unsigned form_operand);
static int x64_immediate_fits(const struct as_expr *expr, unsigned form_operand);
static unsigned x64_hw_number(cg_reg reg);
static int x64_emit_modrm(struct x64_encoded *out, unsigned reg_field, const struct x64_asm_operand *rm, unsigned *rex);
static void x64_put_bytes(struct x64_encoded *out, uint64_t value, unsigned size);
static int x64_resolve_mnemonic(const char *written, char *base, unsigned *condition);
static int x64_resolve_move(const char *rest, char *base, unsigned *condition);

/* Tells whether an x86_64 relocation type requires its target symbol to have type STT_TLS. */
static int
x64_as_is_tls_reloc(
	uint32_t type)
{
	/* TLS relocations on x86_64 (excludes GOT/GOTPCREL and plain data relocations). */
	switch (type) {
	case ZC_R_X86_64_DTPMOD64:
	case ZC_R_X86_64_DTPOFF64:
	case ZC_R_X86_64_TPOFF64:
	case ZC_R_X86_64_TLSGD:
	case ZC_R_X86_64_TLSLD:
	case ZC_R_X86_64_DTPOFF32:
	case ZC_R_X86_64_GOTTPOFF:
	case ZC_R_X86_64_TPOFF32:
	case ZC_R_X86_64_GOTPC32_TLSDESC:
	case ZC_R_X86_64_TLSDESC_CALL:
	case ZC_R_X86_64_TLSDESC:
		return 1;
	default:
		return 0;
	}
}

/*
 * Encodes one parsed instruction.
 *
 * The bytes are laid out as prefixes, REX, opcode, then the ModRM, SIB,
 * displacement and immediate built apart in body (the REX bits are known only
 * after the memory operand has been looked at) and appended behind the opcode.
 */
int
x64_encode(
	const struct x64_asm_inst *inst,
	struct x64_encoded *out,
	const char **message)
{
	char base[X64_MNEMONIC_SIZE];
	struct x64_asm_inst implied;
	struct x64_encoded body;
	const struct x64_form *form;
	const struct x64_sized_instruction *sized;
	const struct x64_asm_operand *operand;
	size_t length;
	unsigned condition;
	unsigned reg_field;
	unsigned rex;
	unsigned opcode_addend;
	unsigned operand_index;
	unsigned opcode_index;
	unsigned hardware;
	unsigned header_length;
	unsigned fixup_index;
	unsigned char byte;
	unsigned segment_prefix;
	int address_prefix;
	unsigned opcode_start;
	char letter;
	int has_high_byte;
	int is_condition;
	int is_vex;
	int is_general;
	int known;
	int different;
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
	is_condition = x64_resolve_mnemonic(inst->mnemonic, base, &condition);
	if (is_condition < 0) {
		*message = "unknown instruction";
		return -1;
	}

	/* The operands written with a string instruction leave only the prefixes they ask for: its forms take none. */
	implied = *inst;
	segment_prefix = 0;
	address_prefix = 0;
	status = x64_imply_string_operands(&implied, base, &segment_prefix, &address_prefix, message);
	if (status != 0)
		return -1;

	/* Goes on with the instruction whose operands are the ones a form takes. */
	inst = &implied;

	/* Finds the first form of the mnemonic that takes these operands. */
	form = x64_find_form(inst, base, &is_vex);

	/* A mnemonic without its size letter takes the letter of its operands. */
	sized = NULL;
	if (form == NULL)
		sized = x64_sized_lookup(base);
	if (sized != NULL) {
		letter = x64_size_letter(sized, inst);
		if (letter == '\0') {
			*message = "the operands do not tell the size: the mnemonic needs a size letter";
			return -1;
		}
		length = strlen(base);
		base[length] = letter;
		base[length + 1] = '\0';
		form = x64_find_form(inst, base, &is_vex);
		if (form == NULL) {
			*message = "operand combination not supported";
			return -1;
		}
	}

	/* Refuses an instruction no form takes, and tells whether its name is known at all. */
	if (form == NULL) {
		known = x64_mnemonic_known(base);
		*message = "operand combination not supported";
		if (!known)
			*message = "unknown instruction";
		return -1;
	}

	/* Refuses the size letter on a direct jump: jmpq is the indirect jump alone, unlike callq. */
	different = strcmp(inst->mnemonic, "jmpq");
	if (different == 0 && form->operands[0] == X64F_REL32) {
		*message = "a jump to a label has no size letter";
		return -1;
	}

	/* Refuses the port register in parentheses where the instruction reads memory. */
	*message = x64_check_addresses(form, inst);
	if (*message != NULL)
		return -1;

	/* Refuses a LOCK prefix on an instruction that cannot be locked. */
	if (inst->lock) {
		status = x64_lock_allowed(form, inst);
		if (!status) {
			*message = "lock prefix needs a read-modify-write instruction with a memory destination";
			return -1;
		}
	}

	/* Refuses a repeat prefix on an instruction it means nothing to. */
	if (inst->rep != 0) {
		status = x64_repeat_allowed(form);
		if (!status) {
			*message = "repeat prefix needs a string instruction, a near return, nop, bsf or bsr";
			return -1;
		}
	}

	/* The W bit comes from the form, or from rex64. */
	rex = 0;
	if (form->rex_w || inst->rex64)
		rex |= X64_REX_W;

	/* Asks for a REX prefix when an operand is the spl, bpl, sil or dil byte register, and notes the prefixes of an address. */
	has_high_byte = 0;
	for (operand_index = 0;
	     operand_index < inst->operand_count;
	     operand_index++) {
		operand = &inst->op[operand_index];
		if (operand->kind == X64_OPD_REG && operand->size == 1) {
			is_general = x64_is_gpr(operand->reg);
			if (is_general) {
				hardware = x64_hw_number(operand->reg);
				if (operand->reg >= X64_AH && operand->reg <= X64_BH) {
					has_high_byte = 1;
				} else if (hardware >= 4 && hardware <= 7) {
					rex |= X64_REX_FORCED;
				}
			}
		}
		if (operand->segment != 0)
			segment_prefix = x64_segment_prefix(operand->segment);
		if (operand->kind == X64_OPD_MEM && operand->address_size == 4)
			address_prefix = 1;
	}

	/* Refuses the prefix words that the instruction has no place for, or that would change how it is read. */
	*message = x64_check_prefixes(form, inst, segment_prefix, is_vex, &address_prefix);
	if (*message != NULL)
		return -1;

	/* Takes the reg field, and the register added to the opcode, from the form. */
	reg_field = 0;
	opcode_addend = 0;
	if (form->modrm == X64_MODRM_REG) {
		hardware = x64_hw_number(inst->op[form->reg_operand].reg);
		reg_field = hardware & 7;
		if (hardware >= 8)
			rex |= X64_REX_R;
	} else if (form->modrm == X64_PLUS_R) {
		hardware = x64_hw_number(inst->op[form->reg_operand].reg);
		opcode_addend = hardware & 7;
		if (hardware >= 8)
			rex |= X64_REX_B;
	} else if (form->modrm == X64_PLUS_I) {
		opcode_addend = inst->op[form->reg_operand].st_index;
	} else if (form->modrm >= 0) {
		reg_field = (unsigned)form->modrm;
	}

	/* The condition code is added to the last opcode byte of j<cc>, set<cc> and cmov<cc>. */
	if (is_condition > 0)
		opcode_addend = condition;

	/* Builds the ModRM, SIB and displacement of the register or memory operand. */
	if (form->rm_operand >= 0) {
		status = x64_emit_modrm(&body, reg_field, &inst->op[form->rm_operand], &rex);
		if (status != 0) {
			*message = x64_error_message(status);
			return -1;
		}
	}

	/* Builds the immediates or the relative displacement. */
	if (form->imm_operand >= 0) {
		status = x64_emit_immediate(&body, form, inst);
		if (status != 0) {
			*message = x64_error_message(status);
			return -1;
		}
	}

	/* The number of a high byte register names another register behind a REX prefix. */
	if (has_high_byte && rex != 0) {
		*message = "%ah, %ch, %dh and %bh cannot be used in an instruction that needs a REX prefix";
		return -1;
	}

	/* Writes the prefix words first, as they were written. */
	for (operand_index = 0;
	     operand_index < inst->prefix_count;
	     operand_index++)
		x64_put_bytes(out, inst->prefixes[operand_index], 1);

	/* Writes the prefixes in a fixed order: repeat, segment, address size, operand size, mandatory prefix, LOCK. */
	if (inst->rep != 0)
		x64_put_bytes(out, inst->rep, 1);
	if (segment_prefix != 0)
		x64_put_bytes(out, segment_prefix, 1);
	if (address_prefix)
		x64_put_bytes(out, X64_PREFIX_ADDRESS_SIZE, 1);
	opcode_start = 0;
	if (is_vex) {
		/* A VEX prefix stands for the mandatory prefix, REX and the 0F escape, which the opcode then leaves out. */
		x64_put_vex(out, form, rex);
		opcode_start = 1;
	} else {
		if (form->operand_size == 2)
			x64_put_bytes(out, X64_PREFIX_OPERAND_SIZE, 1);
		if (form->mandatory_prefix != 0)
			x64_put_bytes(out, form->mandatory_prefix, 1);
		if (inst->lock)
			x64_put_bytes(out, X64_PREFIX_LOCK, 1);

		/* Writes the REX prefix, which comes after every other prefix and just before the opcode. */
		if (rex != 0) {
			byte = (unsigned char)(0x40 | (rex & 0x0F));
			x64_put_bytes(out, byte, 1);
		}
	}

	/* Writes the opcode, adding the condition, register or st(i) number to its last byte. */
	for (opcode_index = opcode_start;
	     opcode_index < form->opcode_length;
	     opcode_index++) {
		byte = form->opcode[opcode_index];
		if (opcode_index + 1 == form->opcode_length)
			byte = (unsigned char)(byte + opcode_addend);
		x64_put_bytes(out, byte, 1);
	}

	/* Appends the ModRM, SIB, displacement and immediate behind the opcode. */
	header_length = out->length;
	if (header_length + body.length > X64_MAX_INSTRUCTION) {
		*message = "the instruction is longer than 15 bytes with its prefixes";
		return -1;
	}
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

	/* A GOT load into a 64-bit register is the one form a linker may relax, so it gets the REX_GOTPCRELX type. */
	different = strcmp(form->mnemonic, "movq");
	if (different == 0 && form->opcode[0] == 0x8B) {
		for (fixup_index = 0;
		     fixup_index < out->fixup_count;
		     fixup_index++) {
			if (out->fixups[fixup_index].reloc_type == ZC_R_X86_64_GOTPCREL)
				out->fixups[fixup_index].reloc_type = ZC_R_X86_64_REX_GOTPCRELX;
		}
	}

	/* Succeeded: the instruction is encoded. */
	return 0;
}

/*
 * Parses one AT&T operand (register, $immediate, memory, branch target): 0, or -1 after a diagnostic.
 *
 * A bare expression (no register, no '$') is a branch target when it stands
 * alone and an absolute memory address under a segment override.
 */
int
x64_parse_operand(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct x64_asm_operand *operand)
{
	struct as_token token;
	char name[16];
	int status;
	unsigned segment;
	int matches;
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
		operand->kind = X64_OPD_IMM;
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
		status = x64_parse_memory(ctx, lex, operand);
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

	/* A segment register: one with ':' overrides the segment of the memory operand that follows, and one without is the register itself (mov). */
	for (segment = 0;
	     x64_segment_names[segment] != NULL;
	     segment++) {
		matches = x64_names_equal_folded(name, x64_segment_names[segment]);
		if (!matches)
			continue;
		accepted = as_lex_accept(lex, ':');
		if (!accepted) {
			operand->kind = X64_OPD_REG;
			operand->reg = X64_SREG_BASE + segment;
			operand->size = 2;
			return 0;
		}
		operand->segment = x64_segment_overrides[segment];
		status = x64_parse_memory(ctx, lex, operand);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Anything else is a register. */
	status = x64_parse_register(ctx, lex, name, operand);
	if (status != 0)
		return -1;

	/* Succeeded: the register operand is parsed. */
	return 0;
}

/*
 * Parses, encodes and emits one instruction line.
 *
 * A leading "lock", repeat prefix, "data16", "addr32", "rex64" or segment
 * register is a prefix word: the real mnemonic follows it.  Prefix words with
 * nothing after them are their bytes alone, which the next statement follows.
 *
 * The mnemonic and the prefix words are read in any case.  An upper case
 * segment register is a prefix only in front of an instruction.  es and ss,
 * which LLVM alone takes as prefixes, are so only in lower case.
 */
static int
x64_as_instruction(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex)
{
	struct x64_asm_inst inst;
	struct x64_encoded encoded;
	struct as_fixup fixup;
	struct as_token token;
	char name[X64_MNEMONIC_SIZE];
	char lowered[X64_MNEMONIC_SIZE];
	const char *message;
	const char *prefix_word;
	const char *folded;
	uint64_t start;
	unsigned fixup_index;
	unsigned number;
	int at_end;
	int accepted;
	int uses_got;
	int status;
	int upper_segment;
	unsigned prefix;
	unsigned written_count;
	unsigned char written[X64_PREFIX_WORDS];
	int64_t mode;

	/* The 16-bit and 32-bit code (.code16, .code16gcc, .code32) is the i386 encoder's. */
	mode = as_get_state(ctx, X64_MODE_SLOT);
	if (mode == X64_MODE_LEGACY)
		return i386_as_instruction(ctx, mnemonic, lex);

	/* Starts from an instruction with no operands. */
	memset(&inst, 0, sizeof(inst));

	/* A prefix is written as its own word before the mnemonic of the instruction it applies to; nothing stands between lock or a repeat prefix and the mnemonic. */
	written_count = 0;
	while (!inst.lock && inst.rep == 0) {
		prefix_word = mnemonic;
		folded = x64_fold_word(prefix_word, lowered, sizeof(lowered));
		prefix = x64_prefix_word(folded);

		/* An upper case segment register that is no prefix is left as an unknown mnemonic. */
		upper_segment = x64_is_segment_prefix(prefix) && strcmp(folded, prefix_word) != 0;
		if (upper_segment) {
			at_end = as_lex_at_end(lex);
			if (at_end || prefix == X64_PREFIX_SEGMENT_ES || prefix == X64_PREFIX_SEGMENT_SS)
				prefix = 0;
		}
		if (prefix == 0)
			break;
		message = x64_note_prefix(&inst, prefix);
		if (message != NULL) {
			zc_error(as_diag(ctx), as_location(ctx), "%s: '%s'", message, prefix_word);
			return -1;
		}
		written[written_count] = (unsigned char)prefix;
		written_count++;

		/* Prefix words that end the statement ("rep; movsb", "lock; cmpxchgl %ecx, (%rdx)") are their bytes, as GNU as writes them. */
		at_end = as_lex_at_end(lex);
		if (at_end) {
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
	inst.mnemonic = x64_fold_word(mnemonic, lowered, sizeof(lowered));

	/* Reads the operands, separated by commas. */
	at_end = as_lex_at_end(lex);
	while (!at_end) {
		if (inst.operand_count == 3) {
			zc_error(as_diag(ctx), as_location(ctx), "too many operands for '%s'", mnemonic);
			return -1;
		}
		status = x64_parse_operand(ctx, lex, &inst.op[inst.operand_count]);
		if (status != 0)
			return -1;
		inst.operand_count++;
		accepted = as_lex_accept(lex, ',');
		if (!accepted)
			break;
	}

	/* An immediate or a displacement that is a distance which varies may take another length in the next pass. */
	for (number = 0; number < inst.operand_count; number++) {
		if (inst.op[number].expr.layout_varies) {
			as_note_varying(ctx);
			break;
		}
	}

	/* Encodes the instruction. */
	status = x64_encode(&inst, &encoded, &message);
	if (status != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "%s: '%s'", message, mnemonic);
		return -1;
	}

	/*
	 * A jump of an x86_64 object without a prefix word takes the short form when the layout lets it reach; a CPU
	 * assembled in one pass, and the 64-bit code of an i386 object, keep the near form.
	 */
	if (ctx->relax != NULL && written_count == 0 && as_target(ctx)->arch == ZC_ARCH_X86_64)
		x64_relax_branch(ctx, &inst, &encoded);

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

		/* A relocation that goes through the GOT is made for the symbol itself, even when it is defined in this object. */
		uses_got = x64_reloc_uses_got(fixup.reloc_type);
		if (uses_got)
			fixup.flags = AS_FIXUP_KEEP_SYMBOL;

		/* The 64-bit code of an i386 object (.code64) takes the i386 relocation of the field. */
		if (as_target(ctx)->arch == ZC_ARCH_I386) {
			status = x64_i386_fixup(ctx, &fixup);
			if (status != 0)
				return -1;
		}
		as_add_fixup(ctx, &fixup);
	}

	/* Succeeded: the instruction is in the section. */
	return 0;
}

/*
 * Rewrites a near jmp or conditional jump to a label into its two-byte form when the assembler says that it reaches.
 *
 * A call has no short form, and loop and jrcxz have no other.  A target with a relocation modifier (@PLT) keeps the
 * form written.  The question is asked with the section offset still at the first byte of the instruction.
 *
 * Values referenced: [SDM2] Vol.2 JMP and Jcc instruction pages, Opcode table (E9 cd, EB cb, 0F 80 cd to 0F 8F cd,
 * 70 cb to 7F cb).
 */
static void
x64_relax_branch(
	struct as_ctx *ctx,
	const struct x64_asm_inst *inst,
	struct x64_encoded *encoded)
{
	struct as_relax_request request;
	struct x64_enc_fixup *fixup;
	int near_jump;
	int near_condition;
	int short_form;

	/* Only a single target that is written without '*' or a modifier can be shortened. */
	if (inst->operand_count != 1)
		return;
	if (inst->op[0].kind != X64_OPD_TARGET || inst->op[0].indirect)
		return;
	if (inst->op[0].expr.modifier != 0)
		return;

	/* Only jmp rel32 (E9) and the conditional jumps (0F 80 to 0F 8F) have a two-byte form. */
	near_jump = 0;
	if (encoded->length == 5 && encoded->bytes[0] == 0xE9)
		near_jump = 1;

	near_condition = 0;
	if (encoded->length == 6 && encoded->bytes[0] == 0x0F && (encoded->bytes[1] & 0xF0) == 0x80)
		near_condition = 1;

	if (near_jump == 0 && near_condition == 0)
		return;

	/* The assembler decides the form from the layout, counting the bytes the near form adds. */
	memset(&request, 0, sizeof(request));
	request.kind = AS_RELAX_BRANCH8;
	request.expr = inst->op[0].expr;
	request.short_length = X64_SHORT_BRANCH_LENGTH;
	request.long_length = encoded->length;
	short_form = as_relax_item(ctx, &request);
	if (!short_form)
		return;

	/* The opcode becomes EB for jmp and 70+cc for a conditional jump, followed by the rel8 field. */
	if (near_jump != 0)
		encoded->bytes[0] = 0xEB;
	else
		encoded->bytes[0] = (unsigned char)(0x70 | (encoded->bytes[1] & 0x0F));

	encoded->bytes[1] = 0;
	encoded->length = X64_SHORT_BRANCH_LENGTH;

	/* The one field moves behind the opcode, and counts from one byte before the end. */
	fixup = &encoded->fixups[0];
	fixup->offset = 1;
	fixup->size = 1;
	fixup->reloc_type = ZC_R_X86_64_PC8;
	fixup->pc_bias = -1;
}

/*
 * Tells whether a relocation type makes the linker give its symbol a slot in the GOT (1), or not (0).
 *
 * Values referenced: [X64] 4.4.1 Table 4.9 (GOTPCREL, GOTPCRELX, REX_GOTPCRELX), and [TLS] 4 (GOTTPOFF, TLSGD, TLSLD).
 * The slot belongs to the symbol, so the relocation cannot be rewritten against the section the symbol is in.
 */
static int
x64_reloc_uses_got(
	uint32_t type)
{
	/* The types whose calculation names a GOT entry of the symbol. */
	switch (type) {
	case ZC_R_X86_64_GOTPCREL:
	case ZC_R_X86_64_GOTPCRELX:
	case ZC_R_X86_64_REX_GOTPCRELX:
	case ZC_R_X86_64_GOTTPOFF:
	case ZC_R_X86_64_TLSGD:
	case ZC_R_X86_64_TLSLD:
		return 1;

	default:
		break;
	}

	/* Any other type is computed from the symbol's address or offset and may name its section. */
	return 0;
}

/*
 * Gives a fixup of the 64-bit code of an i386 object (.code64) the i386 relocation that patches the same field in the
 * same way: 0, or -1 after a diagnostic.  A sign-extended 32-bit field is R_386_32, whose 32 bits are the same.  The
 * i386 object has no 64-bit field, and no global offset table or TLS model for such code, so a modifier or a type of
 * those is refused.
 *
 * Values referenced: [X64] 4.4.1 Table 4.9 and [I386ABI] 3.3.1 Table 3.6 (8, 16, 32, 32S, PC8, PC16, PC32 and PLT32:
 * S + A or S + A - P in a field of 1, 2 or 4 bytes).
 */
static int
x64_i386_fixup(
	struct as_ctx *ctx,
	struct as_fixup *fixup)
{
	uint32_t type;

	/* A modifier was read by the i386 part, so it means nothing to this encoding. */
	if (fixup->expr.modifier != 0) {
		zc_error(as_diag(ctx), as_location(ctx), "a modifier is not supported in 64-bit code of an i386 object");
		return -1;
	}

	/* The types whose calculation is the same in both. */
	switch (fixup->reloc_type) {
	case ZC_R_X86_64_8:
		type = ZC_R_386_8;
		break;

	case ZC_R_X86_64_16:
		type = ZC_R_386_16;
		break;

	case ZC_R_X86_64_32:
	case ZC_R_X86_64_32S:
		type = ZC_R_386_32;
		break;

	case ZC_R_X86_64_PC8:
		type = ZC_R_386_PC8;
		break;

	case ZC_R_X86_64_PC16:
		type = ZC_R_386_PC16;
		break;

	case ZC_R_X86_64_PC32:
		type = ZC_R_386_PC32;
		break;

	case ZC_R_X86_64_PLT32:
		type = ZC_R_386_PLT32;
		break;

	default:
		zc_error(as_diag(ctx), as_location(ctx), "relocation type %u is not supported in 64-bit code of an i386 object", (unsigned)fixup->reloc_type);
		return -1;
	}

	/* Succeeded: the field takes the i386 type. */
	fixup->reloc_type = type;
	return 0;
}

/*
 * Patches a fixup resolved inside the object, or keeps GOT and TLS ones as relocations.
 *
 * Values referenced: [X64] 4.4.1 Relocation Types, Table 4.9 (the field size and the
 * calculation of each type), and [TLS] 4 for the TLS types.
 */
static int
x64_as_apply_fixup(
	struct as_ctx *ctx,
	const struct as_fixup *fixup,
	unsigned char *place,
	int64_t value)
{
	int64_t minimum;
	int64_t maximum;
	unsigned size;
	int full_width;

	/* Takes the size and the range of values of each type that can be written here. */
	full_width = 0;
	switch (fixup->reloc_type) {
	case ZC_R_X86_64_8:
		size = 1;
		minimum = -128;
		maximum = 255;
		break;

	case ZC_R_X86_64_16:
		size = 2;
		minimum = -32768;
		maximum = 65535;
		break;

	case ZC_R_X86_64_32:
		/* Like 8 and 16, the field holds a value worked out here signed or unsigned: -1 is ffffffff. */
		size = 4;
		minimum = -2147483647 - 1;
		maximum = 4294967295;
		break;

	case ZC_R_X86_64_32S:
	case ZC_R_X86_64_PC32:
	case ZC_R_X86_64_PLT32:
		size = 4;
		minimum = -2147483647 - 1;
		maximum = 2147483647;
		break;

	case ZC_R_X86_64_PC8:
		size = 1;
		minimum = -128;
		maximum = 127;
		break;

	case ZC_R_X86_64_PC16:
		size = 2;
		minimum = -32768;
		maximum = 32767;
		break;

	case ZC_R_X86_64_64:
	case ZC_R_X86_64_PC64:
		size = 8;
		minimum = 0;
		maximum = 0;
		full_width = 1;
		break;

	case ZC_R_X86_64_GOTPCREL:
	case ZC_R_X86_64_GOTPCRELX:
	case ZC_R_X86_64_REX_GOTPCRELX:
	case ZC_R_X86_64_GOTTPOFF:
	case ZC_R_X86_64_TLSGD:
	case ZC_R_X86_64_TLSLD:
	case ZC_R_X86_64_TPOFF32:
	case ZC_R_X86_64_DTPOFF32:
	case ZC_R_X86_64_DTPOFF64:
		/* The linker computes these (GOT slots, TLS offsets), so they stay relocations. */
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

	/* Refuses a value the field cannot hold. */
	if (!full_width) {
		if (value < minimum || value > maximum) {
			zc_error(as_diag(ctx), as_location(ctx), "value %ld does not fit in %u bytes", (long)value, size);
			return -1;
		}
	}

	/* Writes the value, least significant byte first. */
	zc_put_le(place, (uint64_t)value, size);

	/* Succeeded: the field is written. */
	return 0;
}

/*
 * Maps @PLT, @GOTPCREL and the TLS modifiers to their numbers, 0 when unknown.
 */
static unsigned
x64_as_modifier(
	const char *name)
{
	const struct x64_modifier_name *entry;
	int equal;

	/* Looks the name up without regard to case. */
	for (entry = x64_modifier_names;
	     entry->name != NULL;
	     entry++) {
		equal = x64_names_equal_folded(name, entry->name);
		if (equal)
			return entry->number;
	}

	/* The target has no such modifier (@tlsdesc and @tlscall are not used). */
	return 0;
}

/*
 * Handles .code64, and .code32, .code16 and .code16gcc, which hand the instructions that follow to the i386 encoder
 * in that mode until the next .code64, and .att_syntax and .intel_syntax, which the i386 encoder reads for both.
 */
static int
x64_as_directive(
	struct as_ctx *ctx,
	const char *name,
	struct as_lexer *lex)
{
	int different;
	int legacy;

	/* The 64-bit mode, the one a file starts in. */
	different = strcmp(name, "code64");
	if (different == 0) {
		as_set_state(ctx, X64_MODE_SLOT, X64_MODE_64);
		return 1;
	}

	/* The 32-bit and 16-bit modes: the i386 encoder keeps which of them is in force. */
	legacy = 0;
	different = strcmp(name, "code32");
	if (different == 0)
		legacy = 1;
	different = strcmp(name, "code16");
	if (different == 0)
		legacy = 1;
	different = strcmp(name, "code16gcc");
	if (different == 0)
		legacy = 1;
	if (legacy) {
		as_set_state(ctx, X64_MODE_SLOT, X64_MODE_LEGACY);
		return i386_as_directive(ctx, name, lex);
	}

	/* The syntax directives are read as on i386 and change no mode: AT&T is accepted, Intel is refused. */
	different = strcmp(name, "att_syntax");
	if (different != 0)
		different = strcmp(name, "intel_syntax");
	if (different == 0)
		return i386_as_directive(ctx, name, lex);

	/* Any other directive is the core's. */
	return 0;
}

/*
 * Returns the relocation of a data directive of size bytes, 0 when none exists.
 *
 * Values referenced: [X64] 4.4.1 Table 4.9 (R_X86_64_8, 16, 32, 64 and the PC forms), and [TLS] 4 for DTPOFF32 and DTPOFF64.
 */
static uint32_t
x64_as_data_reloc(
	unsigned size,
	int pc_relative,
	unsigned modifier)
{
	/* The one modifier a data value may carry is the offset of a TLS symbol in its block. */
	if (modifier == X64_MODIFIER_DTPOFF) {
		if (pc_relative)
			return 0;
		if (size == 4)
			return ZC_R_X86_64_DTPOFF32;
		if (size == 8)
			return ZC_R_X86_64_DTPOFF64;
		return 0;
	}
	if (modifier != 0)
		return 0;

	/* A PC-relative data value. */
	if (pc_relative) {
		if (size == 1)
			return ZC_R_X86_64_PC8;
		if (size == 2)
			return ZC_R_X86_64_PC16;
		if (size == 4)
			return ZC_R_X86_64_PC32;
		if (size == 8)
			return ZC_R_X86_64_PC64;
		return 0;
	}

	/* An absolute data value. */
	if (size == 1)
		return ZC_R_X86_64_8;
	if (size == 2)
		return ZC_R_X86_64_16;
	if (size == 4)
		return ZC_R_X86_64_32;
	if (size == 8)
		return ZC_R_X86_64_64;

	/* Any other size has no relocation. */
	return 0;
}

/*
 * Fills code padding with nop bytes.
 *
 * Values referenced: [SDM2] Vol.2 NOP instruction page (90 is the one-byte no-operation).
 */
static int
x64_as_fill_code(
	unsigned char *out,
	size_t size)
{
	/* Every padding byte is the one-byte no-operation. */
	memset(out, 0x90, size);

	/* Succeeded: any size can be filled. */
	return 0;
}

/*
 * Fills code padding with the no-operation instructions of the mode in force: the i386 encoder's in 16-bit and 32-bit
 * code.
 */
static int
x64_as_fill_code_at(
	struct as_ctx *ctx,
	unsigned char *out,
	size_t size)
{
	int64_t mode;

	/* The 16-bit and 32-bit code pads as the i386 encoder does. */
	mode = as_get_state(ctx, X64_MODE_SLOT);
	if (mode == X64_MODE_LEGACY)
		return i386_as_fill_code_at(ctx, out, size);

	/* The 64-bit code pads with the one-byte instruction. */
	return x64_as_fill_code(out, size);
}

/*
 * Finds the first form of a mnemonic whose operands match, or NULL.
 *
 * *is_vex tells whether the form takes a VEX prefix.
 */
static const struct x64_form *
x64_find_form(
	const struct x64_asm_inst *inst,
	const char *mnemonic,
	int *is_vex)
{
	const struct x64_form *form;
	unsigned table;
	int different;
	int matched;

	/* Tries the forms in table order and takes the first that accepts the operands, noting whether it takes a VEX prefix. */
	*is_vex = 0;
	for (table = 0;
	     x64_form_tables[table] != NULL;
	     table++) {
		for (form = x64_form_tables[table];
		     form->mnemonic != NULL;
		     form++) {
			/* Passes most rows by their first letter, without a call. */
			if (form->mnemonic[0] != mnemonic[0])
				continue;

			different = strcmp(form->mnemonic, mnemonic);
			if (different != 0)
				continue;
			matched = x64_form_matches(form, inst);
			if (matched) {
				*is_vex = (table == X64_VEX_TABLE);
				return form;
			}
		}
	}

	/* No form of the mnemonic takes these operands. */
	return NULL;
}

/*
 * Finds the instruction a mnemonic without a size letter names, or NULL for any other mnemonic.
 */
static const struct x64_sized_instruction *
x64_sized_lookup(
	const char *mnemonic)
{
	const struct x64_sized_instruction *sized;
	int different;

	/* Compares the whole name with each row. */
	for (sized = x64_sized_instructions;
	     sized->name != NULL;
	     sized++) {
		different = strcmp(sized->name, mnemonic);
		if (different == 0)
			return sized;
	}

	/* The mnemonic has its size letter, or takes none. */
	return NULL;
}

/*
 * Returns the size letter the operands of an instruction stand for, or 0 when they do not tell the size.
 *
 * Only the general registers tell it: memory and immediates have no size of
 * their own, and an instruction with a register of any other kind but a segment
 * register is not one of those that take a letter this way.
 */
static char
x64_size_letter(
	const struct x64_sized_instruction *sized,
	const struct x64_asm_inst *inst)
{
	const struct x64_asm_operand *operand;
	unsigned first;
	unsigned limit;
	unsigned index;
	unsigned size;
	char letter;
	int is_segment;
	int is_general;

	/* Takes the operands that may tell the size. */
	first = 0;
	limit = inst->operand_count;
	if (sized->rule == X64_SIZE_DESTINATION && limit > 0)
		first = limit - 1;

	/* The accumulator of a port instruction tells it only when it is written, as one of two operands. */
	if (sized->rule == X64_SIZE_IN || sized->rule == X64_SIZE_OUT) {
		if (limit != 2)
			return '\0';
		if (sized->rule == X64_SIZE_IN)
			first = 1;
		else
			limit = 1;
	}

	/* The last general register among them has the size of the operation. */
	letter = sized->unsized_letter;
	for (index = first;
	     index < limit;
	     index++) {
		operand = &inst->op[index];
		if (operand->kind != X64_OPD_REG)
			continue;

		/* A segment register has no size of its own, and memory it is moved to or from is 16 bits wide. */
		is_segment = operand->reg >= X64_SREG_BASE && operand->reg <= X64_SREG_GS;
		if (is_segment) {
			if (letter == '\0')
				letter = 'w';
			continue;
		}

		/* Any other register belongs to an instruction whose name needs its letter. */
		is_general = x64_is_gpr(operand->reg);
		if (!is_general)
			return '\0';

		/* The size of the register gives the letter. */
		size = operand->size;
		letter = 'b';
		if (size == 2)
			letter = 'w';
		else if (size == 4)
			letter = 'l';
		else if (size == 8)
			letter = 'q';
	}

	/* The letter of the operands, or the one the instruction has without a register. */
	return letter;
}

/*
 * Writes the VEX prefix of a form of the VEX table, whose opcode is 0F and one byte.
 *
 * The R, X and B bits of rex are stored inverted; vvvv is 1111 (unused).  The
 * two-byte C5 form is used when X, B and W are clear, the three-byte C4 form
 * otherwise (map 00001, the 0F escape).
 *
 * Values referenced: [SDM2] Vol.2 2.3.5 "The VEX Prefix" (Figure 2-9) and 2.3.6 (Table 2-9, pp).
 */
static void
x64_put_vex(
	struct x64_encoded *out,
	const struct x64_form *form,
	unsigned rex)
{
	unsigned pp;
	unsigned vex_l;
	unsigned operand_index;
	unsigned last;

	/* The mandatory prefix gives pp: none 00, 66 01, F3 10, F2 11. */
	pp = 0;
	if (form->mandatory_prefix == 0x66)
		pp = 1;
	else if (form->mandatory_prefix == 0xF3)
		pp = 2;
	else if (form->mandatory_prefix == 0xF2)
		pp = 3;

	/* A YMM operand makes the instruction 256 bits wide. */
	vex_l = 0;
	for (operand_index = 0;
	     operand_index < form->operand_count;
	     operand_index++) {
		if (form->operands[operand_index] == X64F_YMM || form->operands[operand_index] == X64F_YMM_M256)
			vex_l = 1;
	}

	/* The last byte is the same in both forms: W (or R in C5) aside, ~vvvv, L and pp. */
	last = (0xFU << 3) | (vex_l << 2) | pp;
	if ((rex & (X64_REX_X | X64_REX_B | X64_REX_W)) == 0) {
		x64_put_bytes(out, 0xC5, 1);
		x64_put_bytes(out, ((rex & X64_REX_R) ? 0x00U : 0x80U) | last, 1);
		return;
	}
	x64_put_bytes(out, 0xC4, 1);
	x64_put_bytes(out, ((rex & X64_REX_R) ? 0x00U : 0x80U) | ((rex & X64_REX_X) ? 0x00U : 0x40U) | ((rex & X64_REX_B) ? 0x00U : 0x20U) | 0x01U, 1);
	x64_put_bytes(out, ((rex & X64_REX_W) ? 0x80U : 0x00U) | last, 1);
}

/*
 * Tells whether an instruction may carry a repeat prefix: 1 or 0.
 *
 * A string instruction takes any of them.  The others are written with a
 * repeat prefix for what the byte does there: "rep ret" is a return of two
 * bytes, which the branch prediction of some processors wants, "repne ret" one
 * that keeps the bounds registers, "rep nop" is pause, and "rep bsf" and "rep
 * bsr" are tzcnt and lzcnt, which an older processor runs as bsf and bsr.
 */
static int
x64_repeat_allowed(
	const struct x64_form *form)
{
	static const char *const names[] = {
		"ret", "retw", "nop", "bsfw", "bsfl", "bsfq", "bsrw", "bsrl", "bsrq", NULL
	};
	const struct x64_string_instruction *string;
	char letter;
	int is_listed;

	/* The instructions that are not string instructions. */
	is_listed = x64_name_listed(form->mnemonic, names);
	if (is_listed)
		return 1;

	/* The forms of the string instructions have no operand; movsb and the like with operands are the extending moves. */
	if (form->operand_count != 0)
		return 0;

	/* A string instruction is one of the names and a size letter. */
	string = x64_string_lookup(form->mnemonic, &letter);
	if (string == NULL)
		return 0;

	/* Succeeded: the form is a string instruction. */
	return 1;
}

/*
 * Finds the string instruction a mnemonic names, with its size letter in *letter (0 when none is written), or NULL.
 */
static const struct x64_string_instruction *
x64_string_lookup(
	const char *mnemonic,
	char *letter)
{
	const struct x64_string_instruction *string;
	size_t stem;
	int different;

	/* The mnemonic is a name of the table, alone or followed by one size letter. */
	for (string = x64_string_instructions;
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

		/* A longer rest, or a letter that is no size, makes another mnemonic (movsd, movsbl). */
		if (mnemonic[stem + 1] != '\0')
			continue;
		if (*letter == 'b' ||
		    *letter == 'w' ||
		    *letter == 'l' ||
		    *letter == 'q')
			return string;
	}

	/* The mnemonic is no string instruction. */
	*letter = '\0';
	return NULL;
}

/*
 * Checks the operands written with a string instruction and takes them away, which leaves what its form takes.
 *
 * The operands name what the instruction always uses, so they only choose an
 * override of the segment of the source, 32-bit addresses, and the size when
 * the mnemonic has no letter but the accumulator is written (stos %al,
 * (%rdi)); base then becomes the mnemonic with the letter.  The accumulator may
 * be left out.  Any other instruction is left as it is.
 *
 * Returns 0, or -1 with message set.
 */
static int
x64_imply_string_operands(
	struct x64_asm_inst *inst,
	char *base,
	unsigned *segment_prefix,
	int *address_prefix,
	const char **message)
{
	const struct x64_string_instruction *string;
	const struct x64_asm_operand *operand;
	unsigned address_size;
	unsigned first_role;
	unsigned role;
	unsigned index;
	char letter;
	char accumulator_letter;
	int has_address;

	/* Only a string instruction with operands has anything to take away. */
	if (inst->operand_count == 0)
		return 0;
	string = x64_string_lookup(base, &letter);
	if (string == NULL)
		return 0;

	/* With a register for the memory of its destination it is no string instruction: movsb %al, %ecx is an extending move. */
	operand = &inst->op[inst->operand_count - 1];
	if (string->roles[1] == X64_STRING_DESTINATION && operand->kind == X64_OPD_REG)
		return 0;

	/* One operand is the memory of an instruction whose other operand is the accumulator. */
	first_role = 0;
	if (inst->operand_count == 1) {
		if (string->roles[0] == X64_STRING_ACCUMULATOR) {
			first_role = 1;
		} else if (string->roles[1] != X64_STRING_ACCUMULATOR) {
			*message = "operand combination not supported";
			return -1;
		}
	} else if (inst->operand_count != 2) {
		*message = "too many operands";
		return -1;
	}

	/* Each operand must be what the instruction uses in its place; notes what the operands choose. */
	address_size = 0;
	has_address = 0;
	accumulator_letter = '\0';
	for (index = 0;
	     index < inst->operand_count;
	     index++) {
		operand = &inst->op[index];
		role = string->roles[first_role + index];
		*message = x64_check_string_operand(operand, role);
		if (*message != NULL)
			return -1;

		/* The accumulator tells the size of the operation, and the port nothing. */
		if (role == X64_STRING_ACCUMULATOR) {
			accumulator_letter = 'b';
			if (operand->size == 2)
				accumulator_letter = 'w';
			else if (operand->size == 4)
				accumulator_letter = 'l';
			else if (operand->size == 8)
				accumulator_letter = 'q';
			continue;
		}
		if (role == X64_STRING_PORT)
			continue;

		/* One prefix gives the size of both addresses. */
		if (has_address && operand->address_size != address_size) {
			*message = "the memory operands of a string instruction must have addresses of one size";
			return -1;
		}

		/* Remembers the size of the address and the override of the source; %ds is its segment without one. */
		has_address = 1;
		address_size = operand->address_size;
		if (role == X64_STRING_SOURCE && operand->segment != X64_SEGMENT_DS)
			*segment_prefix = x64_segment_prefix(operand->segment);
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

	/* The prefix word addr32 contradicts addresses written with the 64-bit registers. */
	if (has_address && address_size != 4) {
		for (index = 0;
		     index < inst->prefix_count;
		     index++) {
			if (inst->prefixes[index] == X64_PREFIX_ADDRESS_SIZE) {
				*message = "the prefix addr32 needs an address of 32-bit registers";
				return -1;
			}
		}
	}

	/* Succeeded: no operand is left, and 32-bit addresses ask for their prefix. */
	inst->operand_count = 0;
	if (address_size == 4)
		*address_prefix = 1;
	return 0;
}

/*
 * Checks that an operand is what a string instruction uses in its place: NULL, or the message of what is wrong.
 */
static const char *
x64_check_string_operand(
	const struct x64_asm_operand *operand,
	unsigned role)
{
	cg_reg base;
	int is_general;
	int is_port;

	/* The accumulator, in any of its sizes. */
	if (role == X64_STRING_ACCUMULATOR) {
		if (operand->kind != X64_OPD_REG || operand->indirect)
			return "operand combination not supported";
		is_general = x64_is_gpr(operand->reg);
		if (!is_general || operand->reg != X64_RAX)
			return "operand combination not supported";
		return NULL;
	}

	/* The port register. */
	if (role == X64_STRING_PORT) {
		is_port = x64_is_port(operand);
		if (!is_port)
			return "operand combination not supported";
		return NULL;
	}

	/* The memory is what the register points to: nothing may be added to it. */
	base = X64_RSI;
	if (role == X64_STRING_DESTINATION)
		base = X64_RDI;
	if (operand->kind != X64_OPD_MEM ||
	    operand->indirect ||
	    operand->base != base ||
	    operand->index != CG_REG_NONE)
		return "a string instruction reads (%rsi) or (%rdi) and writes (%rdi)";
	if (!operand->expr.is_constant || operand->expr.value != 0)
		return "the address of a string instruction cannot have a displacement";

	/* The destination is always in %es, whatever override the instruction has. */
	if (role == X64_STRING_DESTINATION && operand->segment != 0 && operand->segment != X64_SEGMENT_ES)
		return "the segment of the (%rdi) operand of a string instruction is always %es";

	/* Succeeded: the operand is the one the instruction uses. */
	return NULL;
}

/*
 * Refuses (%dx) as a memory operand: NULL, or the message.
 *
 * The parser reads it as an address of 16 bits, which 64-bit code does not
 * have: it is the port of in and out.
 */
static const char *
x64_check_addresses(
	const struct x64_form *form,
	const struct x64_asm_inst *inst)
{
	const struct x64_asm_operand *operand;
	unsigned index;

	/* Looks at each memory operand but the port. */
	for (index = 0;
	     index < inst->operand_count;
	     index++) {
		operand = &inst->op[index];
		if (operand->kind != X64_OPD_MEM || form->operands[index] == X64F_DX)
			continue;
		if (operand->address_size == 2)
			return "the base of a memory operand must be a 64-bit or 32-bit register, %rip or %eip";
	}

	/* Succeeded: every operand has an address the forms encode. */
	return NULL;
}

/*
 * Returns the prefix byte of a segment override, or 0 for none.
 *
 * In 64-bit code the processor ignores the overrides of %es, %cs, %ss and %ds
 * ([SDM1] Vol.1 3.4.2.1 "Segment Registers in 64-Bit Mode"); the byte is there
 * because the source asks for it.
 */
static unsigned
x64_segment_prefix(
	unsigned segment)
{
	/* Each segment register has its prefix. */
	switch (segment) {
	case X64_SEGMENT_FS:
		return X64_PREFIX_SEGMENT_FS;

	case X64_SEGMENT_GS:
		return X64_PREFIX_SEGMENT_GS;

	case X64_SEGMENT_ES:
		return X64_PREFIX_SEGMENT_ES;

	case X64_SEGMENT_CS:
		return X64_PREFIX_SEGMENT_CS;

	case X64_SEGMENT_SS:
		return X64_PREFIX_SEGMENT_SS;

	case X64_SEGMENT_DS:
		return X64_PREFIX_SEGMENT_DS;

	default:
		break;
	}

	/* No override is written. */
	return 0;
}

/*
 * Tells whether an operand is the port register, written %dx or (%dx).
 */
static int
x64_is_port(
	const struct x64_asm_operand *operand)
{
	/* A star marks the target of a call or jump, never a port. */
	if (operand->indirect)
		return 0;

	/* The 16-bit register itself. */
	if (operand->kind == X64_OPD_REG) {
		if (operand->reg == X64_RDX && operand->size == 2)
			return 1;
		return 0;
	}

	/* The register in parentheses, as if it were an address; the parser lets no other 16-bit base through. */
	if (operand->kind != X64_OPD_MEM)
		return 0;
	if (operand->address_size != 2 || operand->index != CG_REG_NONE)
		return 0;
	if (operand->segment != 0)
		return 0;
	if (!operand->expr.is_constant || operand->expr.value != 0)
		return 0;

	/* Succeeded: the operand is the port. */
	return 1;
}

/*
 * Adds a prefix word to an instruction: NULL, or the message when one of its kind is there already.
 */
static const char *
x64_note_prefix(
	struct x64_asm_inst *inst,
	unsigned prefix)
{
	unsigned index;
	int is_size;

	/* The prefixes with a field of their own; lock and the repeat prefixes are the last word before the mnemonic. */
	if (prefix == X64_PREFIX_LOCK) {
		inst->lock = 1;
		return NULL;
	}
	if (prefix == X64_PREFIX_REP || prefix == X64_PREFIX_REPNE) {
		inst->rep = (unsigned char)prefix;
		return NULL;
	}
	if (prefix == X64_PREFIX_REX_W) {
		if (inst->rex64)
			return "the prefix is written twice";
		inst->rex64 = 1;
		return NULL;
	}

	/* Of the operand size, the address size and the segments, one each. */
	is_size = 0;
	if (prefix == X64_PREFIX_OPERAND_SIZE || prefix == X64_PREFIX_ADDRESS_SIZE)
		is_size = 1;
	for (index = 0;
	     index < inst->prefix_count;
	     index++) {
		if (inst->prefixes[index] == prefix)
			return "the prefix is written twice";
		if (!is_size &&
		    inst->prefixes[index] != X64_PREFIX_OPERAND_SIZE &&
		    inst->prefixes[index] != X64_PREFIX_ADDRESS_SIZE)
			return "only one segment prefix can be written";
	}

	/* Succeeded: the byte goes after those before it. */
	inst->prefixes[inst->prefix_count] = (unsigned char)prefix;
	inst->prefix_count++;
	return NULL;
}

/*
 * Checks the prefix words data16, addr32, rex64 and the segment registers against the instruction: NULL, or the message.
 *
 * A prefix the instruction already has is refused, and so is a size that would
 * make the processor read fewer or more bytes of an immediate or a
 * displacement than the form writes.  addr32 is the prefix of an address of
 * 32-bit registers, so *address_prefix is cleared: the byte is written once.
 *
 * Values referenced: [SDM2] Vol.2 2.1.1 Instruction Prefixes, 2.2.1.2 (REX.W makes 66 mean nothing) and 2.2.1.5
 * (Immediates: only B8+r has a 64-bit immediate with REX.W).
 */
static const char *
x64_check_prefixes(
	const struct x64_form *form,
	const struct x64_asm_inst *inst,
	unsigned segment_prefix,
	int is_vex,
	int *address_prefix)
{
	const struct x64_asm_operand *operand;
	unsigned immediate_size;
	unsigned index;
	int is_memory;

	/*
	 * rex64 is the W bit of an instruction that has not set it.  It would make the form B8+r read an immediate of 64
	 * bits, and a word operation, whose prefix 66 means nothing beside it, one of 64 or 32 bits.  The 16-bit count of a
	 * return (C2 and CA) is no operand and keeps its size.
	 */
	immediate_size = 0;
	if (form->imm_operand >= 0)
		immediate_size = x64_immediate_size(form->operands[form->imm_operand]);
	if (inst->rex64) {
		if (form->rex_w || is_vex)
			return "the instruction cannot have the prefix rex64";
		if (form->modrm == X64_PLUS_R && immediate_size == 4)
			return "the prefix rex64 changes the size of the immediate";
		if (form->operand_size == 2 && immediate_size == 2 && form->opcode[0] != 0xC2 && form->opcode[0] != 0xCA)
			return "the prefix rex64 changes the size of the immediate";
	}

	/* Checks each prefix word against the form. */
	for (index = 0;
	     index < inst->prefix_count;
	     index++) {
		switch (inst->prefixes[index]) {
		case X64_PREFIX_OPERAND_SIZE:
			/* The prefix of a word operation, and one that belongs to the opcode of an instruction of the 0F map. */
			if (form->operand_size == 2 || is_vex)
				return "the instruction cannot have the prefix data16";
			if (form->mandatory_prefix != 0 && form->opcode[0] == 0x0F)
				return "the instruction cannot have the prefix data16";
			if (immediate_size == 4 && !form->rex_w && !inst->rex64)
				return "the prefix data16 changes the size of the immediate or the displacement";
			break;

		case X64_PREFIX_ADDRESS_SIZE:
			/* jecxz has the prefix already, and an address must have the size it says. */
			if (form->mandatory_prefix == X64_PREFIX_ADDRESS_SIZE)
				return "the instruction cannot have the prefix addr32";
			is_memory = 0;
			operand = NULL;
			if (form->rm_operand >= 0) {
				operand = &inst->op[form->rm_operand];
				is_memory = x64_is_memory(operand);
			}
			if (is_memory && operand->address_size != 4)
				return "the prefix addr32 needs an address of 32-bit registers";
			*address_prefix = 0;
			break;

		default:
			/* A segment register. */
			if (segment_prefix != 0)
				return "only one segment prefix can be written";
			break;
		}
	}

	/* Succeeded: every prefix word has its place. */
	return NULL;
}

/*
 * Returns the prefix byte a prefix word stands for, or 0 for any other word.
 *
 * The words are lock, rep and its other names, data16, addr32, the segment
 * registers, and rex64, whose byte is a REX prefix with the W bit alone.
 */
static unsigned
x64_prefix_word(
	const char *word)
{
	static const struct {
		const char *word;
		unsigned byte;
	} prefixes[] = {
		{ "lock", X64_PREFIX_LOCK },
		{ "rep", X64_PREFIX_REP },
		{ "repe", X64_PREFIX_REP },
		{ "repz", X64_PREFIX_REP },
		{ "repne", X64_PREFIX_REPNE },
		{ "repnz", X64_PREFIX_REPNE },
		{ "data16", X64_PREFIX_OPERAND_SIZE },
		{ "addr32", X64_PREFIX_ADDRESS_SIZE },
		{ "rex64", X64_PREFIX_REX_W },
		{ "es", X64_PREFIX_SEGMENT_ES },
		{ "cs", X64_PREFIX_SEGMENT_CS },
		{ "ss", X64_PREFIX_SEGMENT_SS },
		{ "ds", X64_PREFIX_SEGMENT_DS },
		{ "fs", X64_PREFIX_SEGMENT_FS },
		{ "gs", X64_PREFIX_SEGMENT_GS },
		{ NULL, 0 }
	};
	unsigned index;
	int different;

	/* Looks the word up among the prefix words. */
	for (index = 0;
	     prefixes[index].word != NULL;
	     index++) {
		different = strcmp(word, prefixes[index].word);
		if (different == 0)
			return prefixes[index].byte;
	}

	/* Any other word is a mnemonic. */
	return 0;
}

/*
 * Returns a mnemonic or prefix word in lower case, in lowered, as LLVM and
 * GNU as read it in any case; one too long for lowered names nothing and is
 * returned as written.
 */
static const char *
x64_fold_word(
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
 * Tells whether a prefix byte is that of a segment register.
 */
static int
x64_is_segment_prefix(
	unsigned prefix)
{
	return prefix == X64_PREFIX_SEGMENT_ES || prefix == X64_PREFIX_SEGMENT_CS || prefix == X64_PREFIX_SEGMENT_SS ||
	    prefix == X64_PREFIX_SEGMENT_DS || prefix == X64_PREFIX_SEGMENT_FS || prefix == X64_PREFIX_SEGMENT_GS;
}

/*
 * Tells whether a parsed operand fits a form's operand position.
 */
static int
x64_operand_matches(
	const struct x64_asm_operand *operand,
	unsigned form_operand)
{
	unsigned size;
	int is_general;
	int is_vector;
	int is_memory;
	int fits;

	/* Classifies the operand: a general register, an XMM register, or memory (a bare address counts as memory here). */
	is_general = 0;
	is_vector = 0;
	if (operand->kind == X64_OPD_REG) {
		is_general = x64_is_gpr(operand->reg);
		is_vector = x64_is_xmm(operand->reg);
	}
	is_memory = x64_is_memory(operand);

	/* Compares by the kind of operand the form wants. */
	switch (form_operand) {
	case X64F_R8:
	case X64F_R16:
	case X64F_R32:
	case X64F_R64:
		size = 1U << (form_operand - X64F_R8);
		if (!is_general)
			return 0;
		if (operand->size != size)
			return 0;
		return 1;

	case X64F_RM8:
	case X64F_RM16:
	case X64F_RM32:
	case X64F_RM64:
		size = 1U << (form_operand - X64F_RM8);
		if (is_memory)
			return 1;
		if (!is_general)
			return 0;
		if (operand->size != size)
			return 0;
		return 1;

	case X64F_M:
	case X64F_M16:
	case X64F_M32:
	case X64F_M64:
	case X64F_M80:
		if (is_memory)
			return 1;
		return 0;

	case X64F_XMM:
	case X64F_YMM:
		size = (form_operand == X64F_YMM) ? 32U : 16U;
		if (is_vector && operand->size == size)
			return 1;
		return 0;

	case X64F_XMM_M32:
	case X64F_XMM_M64:
	case X64F_XMM_M128:
	case X64F_YMM_M256:
		size = (form_operand == X64F_YMM_M256) ? 32U : 16U;
		if (is_memory)
			return 1;
		if (is_vector && operand->size == size)
			return 1;
		return 0;

	case X64F_IMM8:
	case X64F_IMM8U:
	case X64F_IMM16:
	case X64F_IMM32:
	case X64F_IMM32U:
	case X64F_IMM64:
	case X64F_IMM8W:
	case X64F_IMM8L:
	case X64F_ONE:
		if (operand->kind != X64_OPD_IMM)
			return 0;
		fits = x64_immediate_fits(&operand->expr, form_operand);
		return fits;

	case X64F_REL32:
	case X64F_REL8:
		if (operand->kind == X64_OPD_TARGET)
			return 1;
		return 0;

	case X64F_CR:
		if (operand->kind != X64_OPD_REG)
			return 0;
		return x64_is_control(operand->reg);

	case X64F_SREG:
	case X64F_SREG_LOAD:
		if (operand->kind != X64_OPD_REG)
			return 0;
		if (operand->reg < X64_SREG_BASE || operand->reg > X64_SREG_GS)
			return 0;
		if (form_operand == X64F_SREG_LOAD && operand->reg == X64_SREG_CS)
			return 0;
		return 1;

	case X64F_FS:
	case X64F_GS:
		if (operand->kind != X64_OPD_REG)
			return 0;
		if (form_operand == X64F_FS && operand->reg != X64_SREG_FS)
			return 0;
		if (form_operand == X64F_GS && operand->reg != X64_SREG_GS)
			return 0;
		return 1;

	case X64F_DR:
		if (operand->kind != X64_OPD_REG)
			return 0;
		if (operand->reg < X64_DR_BASE || operand->reg > X64_DR7)
			return 0;
		return 1;

	case X64F_CL:
		if (!is_general)
			return 0;
		if (operand->size != 1)
			return 0;
		if (operand->reg != X64_RCX)
			return 0;
		return 1;

	case X64F_AL:
	case X64F_AX:
	case X64F_EAX:
	case X64F_RAX:
		size = 1U << (form_operand - X64F_AL);
		if (!is_general)
			return 0;
		if (operand->size != size)
			return 0;
		if (operand->reg != X64_RAX)
			return 0;
		return 1;

	case X64F_DX:
		return x64_is_port(operand);

	case X64F_ST0:
		if (operand->kind != X64_OPD_REG)
			return 0;
		if (operand->size != X64_SIZE_X87)
			return 0;
		if (operand->st_index != 0)
			return 0;
		return 1;

	case X64F_STI:
		if (operand->kind != X64_OPD_REG)
			return 0;
		if (operand->size != X64_SIZE_X87)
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
 * A constant is judged by its range; a symbol only fits the widths a
 * relocation exists for (32-bit signed or unsigned, 64-bit).
 */
static int
x64_immediate_fits(
	const struct as_expr *expr,
	unsigned form_operand)
{
	int64_t minimum;
	int64_t maximum;
	int symbolic;

	/* A value known only to the linker needs a relocation, which the 32-bit and 64-bit fields have. */
	symbolic = x64_is_symbolic(expr);
	if (symbolic) {
		if (form_operand == X64F_IMM32) {
			if (expr->modifier == 0)
				return 1;
			if (expr->modifier == X64_MODIFIER_TPOFF)
				return 1;
			if (expr->modifier == X64_MODIFIER_DTPOFF)
				return 1;
			return 0;
		}
		if (form_operand == X64F_IMM32U || form_operand == X64F_IMM64) {
			if (expr->modifier == 0)
				return 1;
			return 0;
		}
		return 0;
	}

	/* Judges a constant by the range of the field. */
	switch (form_operand) {
	case X64F_IMM8:
		minimum = -128;
		maximum = 127;
		break;

	case X64F_IMM8W:
		/* The values from 0xff80 to 0xffff are the negative ones written unsigned. */
		if (expr->value >= 0xFF80 && expr->value <= 0xFFFF)
			return 1;
		minimum = -128;
		maximum = 127;
		break;

	case X64F_IMM8L:
		/* The values from 0xffffff80 to 0xffffffff are the negative ones written unsigned. */
		if (expr->value >= 0xFFFFFF80 && expr->value <= 0xFFFFFFFF)
			return 1;
		minimum = -128;
		maximum = 127;
		break;

	case X64F_IMM8U:
		minimum = -128;
		maximum = 255;
		break;

	case X64F_ONE:
		minimum = 1;
		maximum = 1;
		break;

	case X64F_IMM16:
		minimum = -32768;
		maximum = 65535;
		break;

	case X64F_IMM32:
	case X64F_IMM32U:
		minimum = -2147483647 - 1;
		maximum = 4294967295;
		break;

	case X64F_IMM64:
		return 1;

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
 * Returns the hardware number of a register.
 */
static unsigned
x64_hw_number(
	cg_reg reg)
{
	int is_vector;
	int is_general;
	int is_control;

	/* An XMM register's number is its place among the XMM registers. */
	is_vector = x64_is_xmm(reg);
	if (is_vector)
		return reg - X64_XMM0;

	/* The high byte registers have the numbers after those of the low bytes of the same registers. */
	if (reg >= X64_AH && reg <= X64_BH)
		return reg - X64_HIGH_BYTE_BASE + X64_HIGH_BYTE_NUMBER;

	/* A general register's number is its place among the general registers. */
	is_general = x64_is_gpr(reg);
	if (is_general)
		return reg - X64_RAX;

	/* A control register's number is the number in its name. */
	is_control = x64_is_control(reg);
	if (is_control)
		return reg - X64_CR_BASE;

	/* A segment register's number is its place among the segment registers. */
	if (reg >= X64_SREG_BASE && reg <= X64_SREG_GS)
		return reg - X64_SREG_BASE;

	/* A debug register's number is the number in its name. */
	if (reg >= X64_DR_BASE && reg <= X64_DR7)
		return reg - X64_DR_BASE;

	/* The parser and the matching never let any other register reach the encoder. */
	zc_internal_error(__FILE__, __LINE__, "register without a hardware number");
	return 0;
}

/*
 * Writes the ModRM, SIB and displacement of a register or memory operand.
 *
 * Returns 0, or a negative X64_ERR_* code.  The REX bits the operand needs are
 * added to *rex.
 */
static int
x64_emit_modrm(
	struct x64_encoded *out,
	unsigned reg_field,
	const struct x64_asm_operand *rm,
	unsigned *rex)
{
	const struct as_expr *expr;
	uint32_t type;
	cg_reg base;
	cg_reg index;
	unsigned mod;
	unsigned rm_field;
	unsigned scale_bits;
	unsigned hardware;
	unsigned base_low;
	unsigned index_low;
	int needs_sib;
	int symbolic;
	int rip_relative;
	int base_is_general;
	int index_is_general;
	int status;

	/* A register operand is the whole encoding: mod 11 and the register number. */
	if (rm->kind == X64_OPD_REG) {
		hardware = x64_hw_number(rm->reg);
		if (hardware >= 8)
			*rex |= X64_REX_B;
		x64_put_bytes(out, 0xC0U | (reg_field << 3) | (hardware & 7), 1);
		return 0;
	}

	/* A bare address (kind TARGET) is an absolute memory operand with no registers. */
	base = rm->base;
	index = rm->index;
	if (rm->kind == X64_OPD_TARGET) {
		base = CG_REG_NONE;
		index = CG_REG_NONE;
	}

	/* The base is a general register or the instruction pointer; the index is a general register other than rsp. */
	base_is_general = x64_is_gpr(base);
	index_is_general = x64_is_gpr(index);
	if (base != CG_REG_NONE && base != X64_RIP && !base_is_general)
		return X64_ERR_MEMORY;
	if (index != CG_REG_NONE && !index_is_general)
		return X64_ERR_MEMORY;
	if (index == X64_RSP)
		return X64_ERR_MEMORY;
	if (base == X64_RIP && index != CG_REG_NONE)
		return X64_ERR_MEMORY;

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
			return X64_ERR_MEMORY;
		}
	}

	/* A displacement that holds a symbol is left to a relocation; any other is a number. */
	expr = &rm->expr;
	symbolic = x64_is_symbolic(expr);
	rip_relative = base == X64_RIP;

	/* Takes the REX bits of the index and the base. */
	index_low = 4;
	if (index != CG_REG_NONE) {
		hardware = x64_hw_number(index);
		if (hardware >= 8)
			*rex |= X64_REX_X;
		index_low = hardware & 7;
	}
	base_low = 5;
	if (base != CG_REG_NONE && !rip_relative) {
		hardware = x64_hw_number(base);
		if (hardware >= 8)
			*rex |= X64_REX_B;
		base_low = hardware & 7;
	}

	/* Finds the relocation type of a displacement that holds a symbol. */
	type = 0;
	if (symbolic) {
		status = x64_displacement_type(expr, rip_relative, &type);
		if (status != 0)
			return status;

		/* An address of 32 bits is not sign-extended: the field holds the whole of it. */
		if (rm->address_size == 4 && type == ZC_R_X86_64_32S)
			type = ZC_R_X86_64_32;
	}

	/* RIP-relative: mod 00, rm 101 and a 32-bit displacement from the next instruction. */
	if (rip_relative) {
		x64_put_bytes(out, ((reg_field << 3) | 5), 1);
		if (symbolic) {
			x64_add_fixup(out, out->length, 4, 1, type, expr);
			x64_put_bytes(out, 0, 4);
		} else {
			if (expr->value < -2147483647 - 1 || expr->value > 2147483647)
				return X64_ERR_DISPLACEMENT;
			x64_put_bytes(out, (uint64_t)expr->value, 4);
		}
		return 0;
	}

	/* No base register: mod 00, rm 100, a SIB byte whose base is 101 (none) and a 32-bit displacement. */
	if (base == CG_REG_NONE) {
		x64_put_bytes(out, ((reg_field << 3) | 4), 1);
		x64_put_bytes(out, (scale_bits << 6) | (index_low << 3) | 5, 1);
		if (symbolic) {
			x64_add_fixup(out, out->length, 4, 0, type, expr);
			x64_put_bytes(out, 0, 4);
		} else {
			if (expr->value < -2147483647 - 1 || expr->value > 2147483647)
				return X64_ERR_DISPLACEMENT;
			x64_put_bytes(out, (uint64_t)expr->value, 4);
		}
		return 0;
	}

	/* A base register: the displacement is omitted for 0, 8 bits for -128 to 127, otherwise 32 bits. */
	mod = 2;
	if (symbolic) {
		mod = 2;
	} else if (expr->value < -2147483647 - 1 || expr->value > 2147483647) {
		return X64_ERR_DISPLACEMENT;
	} else if (expr->value == 0 && base_low != 5) {
		mod = 0;
	} else if (expr->value >= -128 && expr->value <= 127) {
		mod = 1;
	}

	/* An index, or a base of rsp or r12, is written through a SIB byte, and rm 100 announces it. */
	needs_sib = 0;
	if (index != CG_REG_NONE)
		needs_sib = 1;
	if (base_low == 4)
		needs_sib = 1;
	rm_field = base_low;
	if (needs_sib)
		rm_field = 4;
	x64_put_bytes(out, (mod << 6) | (reg_field << 3) | rm_field, 1);
	if (needs_sib)
		x64_put_bytes(out, (scale_bits << 6) | (index_low << 3) | base_low, 1);

	/* Writes the displacement. */
	if (mod == 1) {
		x64_put_bytes(out, (uint64_t)expr->value, 1);
	} else if (mod == 2) {
		if (symbolic) {
			x64_add_fixup(out, out->length, 4, 0, type, expr);
			x64_put_bytes(out, 0, 4);
		} else {
			x64_put_bytes(out, (uint64_t)expr->value, 4);
		}
	}

	/* Succeeded: the operand is encoded. */
	return 0;
}

/*
 * Appends a little-endian value of size bytes to an encoded instruction.
 */
static void
x64_put_bytes(
	struct x64_encoded *out,
	uint64_t value,
	unsigned size)
{
	unsigned index;

	/* No instruction of the table is longer than the architecture's 15 bytes. */
	if (out->length + size > X64_MAX_INSTRUCTION)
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
 * Returns 0 for an ordinary mnemonic (copied to base in the spelling the forms
 * have), 1 for a conditional jump, set or move (base becomes "j<cc>", "set<cc>"
 * or "cmov<cc>" with the size letter that is written, and *condition the tttn
 * code), or -1 for a mnemonic that is too long or a condition that does not
 * exist.
 */
static int
x64_resolve_mnemonic(
	const char *written,
	char *base,
	unsigned *condition)
{
	const struct x64_mnemonic_alias *alias;
	char condition_name[X64_MNEMONIC_SIZE];
	size_t length;
	int found;
	int different;
	int is_plain;

	/* Refuses a name that would not fit the buffer with a size letter after it. */
	length = strlen(written);
	if (length + 1 >= X64_MNEMONIC_SIZE)
		return -1;

	/* A second spelling is replaced by the one the forms have. */
	for (alias = x64_mnemonic_aliases;
	     alias->written != NULL;
	     alias++) {
		different = strcmp(written, alias->written);
		if (different == 0) {
			strcpy(base, alias->mnemonic);
			*condition = 0;
			return 0;
		}
	}

	/* sal is shl, with the letter of its size or without. */
	different = strncmp(written, "sal", 3);
	if (different == 0) {
		strcpy(base, "shl");
		strcat(base, written + 3);
		*condition = 0;
		return 0;
	}

	/* A conditional jump is j followed by a condition name; jmp and the jumps that test %rcx are none. */
	is_plain = x64_name_listed(written, x64_plain_jumps);
	if (written[0] == 'j' && !is_plain) {
		found = x64_condition_lookup(written + 1, condition);
		if (!found)
			return -1;
		strcpy(base, "j<cc>");
		return 1;
	}

	/* A conditional set is set followed by a condition name, and the letter of its byte operand may follow the name. */
	different = strncmp(written, "set", 3);
	if (different == 0) {
		strcpy(condition_name, written + 3);
		found = x64_condition_lookup(condition_name, condition);

		/* The whole rest is the condition when it is one (setb); only otherwise is its last letter the size (setbb). */
		if (!found &&
		    length > 4 &&
		    written[length - 1] == 'b') {
			condition_name[length - 4] = '\0';
			found = x64_condition_lookup(condition_name, condition);
		}

		/* Refuses a condition that does not exist. */
		if (!found)
			return -1;
		strcpy(base, "set<cc>");
		return 1;
	}

	/* A conditional move is cmov followed by a condition name and perhaps a size letter. */
	different = strncmp(written, "cmov", 4);
	if (different == 0) {
		found = x64_resolve_move(written + 4, base, condition);
		return found;
	}

	/* Any other mnemonic is used as written. */
	strcpy(base, written);
	*condition = 0;
	return 0;
}

/*
 * Splits what follows "cmov" into a condition and the size letter after it.
 *
 * Returns 1 with base "cmov<cc>", followed by the letter when there is one, and
 * the tttn code in *condition, or -1 for a condition that does not exist.  The
 * whole rest is the condition when it is one: cmovl moves on "less" and has no
 * size letter, and cmovll is the same move of 32 bits.
 */
static int
x64_resolve_move(
	const char *rest,
	char *base,
	unsigned *condition)
{
	char condition_name[X64_MNEMONIC_SIZE];
	size_t length;
	char letter[2];
	int found;

	/* The whole rest may be the condition. */
	strcpy(base, "cmov<cc>");
	found = x64_condition_lookup(rest, condition);
	if (found)
		return 1;

	/* Otherwise its last letter must be a size. */
	length = strlen(rest);
	if (length < 2)
		return -1;
	letter[0] = rest[length - 1];
	letter[1] = '\0';
	if (letter[0] != 'w' &&
	    letter[0] != 'l' &&
	    letter[0] != 'q')
		return -1;

	/* What stands before the letter is the condition. */
	strcpy(condition_name, rest);
	condition_name[length - 1] = '\0';
	found = x64_condition_lookup(condition_name, condition);
	if (!found)
		return -1;
	strcat(base, letter);

	/* Succeeded: the condition and the size are known. */
	return 1;
}

/*
 * Tells whether a register id is a general register.
 */
static int
x64_is_gpr(
	cg_reg reg)
{
	/* The general registers are numbered from rax to r15. */
	if (reg >= X64_RAX && reg <= X64_R15)
		return 1;

	/* The high bytes are parts of four of them, with numbers of their own. */
	if (reg >= X64_AH && reg <= X64_BH)
		return 1;

	/* Anything else, the XMM registers and the instruction pointer included, is not one. */
	return 0;
}

/*
 * Tells whether a register id is an XMM register.
 */
static int
x64_is_xmm(
	cg_reg reg)
{
	/* The XMM registers are numbered from xmm0 to xmm15. */
	if (reg >= X64_XMM0 && reg <= X64_XMM15)
		return 1;

	/* Anything else is not one. */
	return 0;
}

/*
 * Tells whether a register id is a control register.
 */
static int
x64_is_control(
	cg_reg reg)
{
	/* The control registers are numbered from cr0, by their hardware number. */
	if (reg >= X64_CR_BASE && reg <= X64_CR8)
		return 1;

	/* Anything else is not one. */
	return 0;
}

/*
 * Tells whether an operand is memory: written with parentheses or a segment, or a bare address.
 */
static int
x64_is_memory(
	const struct x64_asm_operand *operand)
{
	/* A memory operand with a base, an index or a segment. */
	if (operand->kind == X64_OPD_MEM)
		return 1;

	/* A bare address reads as an absolute memory operand when the instruction takes memory. */
	if (operand->kind == X64_OPD_TARGET)
		return 1;

	/* Registers and immediates are not memory. */
	return 0;
}

/*
 * Tells whether an expression still holds a symbol, so that its value is left to a relocation.
 */
static int
x64_is_symbolic(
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
 * Tells whether the table has a form of this mnemonic at all.
 */
static int
x64_mnemonic_known(
	const char *mnemonic)
{
	const struct x64_form *form;
	unsigned table;
	int different;

	/* Looks for any form with the name in every table. */
	for (table = 0;
	     x64_form_tables[table] != NULL;
	     table++) {
		for (form = x64_form_tables[table];
		     form->mnemonic != NULL;
		     form++) {
			different = strcmp(form->mnemonic, mnemonic);
			if (different == 0)
				return 1;
		}
	}

	/* No form has this name. */
	return 0;
}

/*
 * Tells whether an instruction may carry the LOCK prefix.
 *
 * Values referenced: [SDM2] Vol.2 LOCK instruction page (ADD, ADC, AND, BTC,
 * BTR, BTS, CMPXCHG, CMPXCHG8B, CMPXCHG16B, DEC, INC, NEG, NOT, OR, SBB, SUB, XOR,
 * XADD and XCHG with a memory destination operand).  The operands of XCHG are
 * alike, so its memory may be written first.
 */
static int
x64_lock_allowed(
	const struct x64_form *form,
	const struct x64_asm_inst *inst)
{
	static const char *const lockable[] = { "add", "adc", "sub", "sbb", "and", "or", "xor", "inc", "dec", "neg", "not", "btc", "btr", "bts", "xadd", "cmpxchg", "cmpxchg8", "cmpxchg16", "xchg", NULL };
	char name[16];
	size_t length;
	unsigned index;
	int different;
	int is_memory;

	/* The mnemonic is a name and a size letter; the name is what decides (the b of cmpxchg8b counts as a letter). */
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

	/* The destination, the last operand, must be memory. */
	if (inst->operand_count == 0)
		return 0;
	is_memory = x64_is_memory(&inst->op[inst->operand_count - 1]);
	different = strcmp(name, "xchg");
	if (!is_memory && different == 0)
		is_memory = x64_is_memory(&inst->op[0]);
	if (!is_memory)
		return 0;

	/* Succeeded: the instruction can be locked. */
	return 1;
}

/*
 * Tells whether every operand of an instruction is accepted by a form of the right mnemonic.
 */
static int
x64_form_matches(
	const struct x64_form *form,
	const struct x64_asm_inst *inst)
{
	unsigned index;
	int is_branch;
	int wants_indirect;
	int matched;
	int different;

	/* The operand count must be the form's. */
	if (inst->operand_count != form->operand_count)
		return 0;

	/* Only the indirect forms of call and jmp, near or far, take an operand written with '*'. */
	is_branch = 0;
	different = strcmp(form->mnemonic, "call");
	if (different == 0)
		is_branch = 1;
	different = strcmp(form->mnemonic, "jmp");
	if (different == 0)
		is_branch = 1;
	different = strncmp(form->mnemonic, "lcall", 5);
	if (different == 0)
		is_branch = 1;
	different = strncmp(form->mnemonic, "ljmp", 4);
	if (different == 0)
		is_branch = 1;

	/* Each operand must be of the kind the form wants in that place. */
	for (index = 0;
	     index < form->operand_count;
	     index++) {
		matched = x64_operand_matches(&inst->op[index], form->operands[index]);
		if (!matched)
			return 0;

		/* A 64-bit operation (push included, which needs no REX.W) takes a sign-extended 32-bit immediate: no larger than 2^31 - 1. */
		if (form->operands[index] == X64F_IMM32 && (form->rex_w || strcmp(form->mnemonic, "pushq") == 0)) {
			if (inst->op[index].expr.is_constant && inst->op[index].expr.value > 2147483647)
				return 0;
		}

		/* A star is written exactly when the form is the indirect form of a branch. */
		wants_indirect = 0;
		if (index == 0 &&
		    is_branch &&
		    form->operands[0] != X64F_REL32)
			wants_indirect = 1;
		if (inst->op[index].indirect != wants_indirect)
			return 0;
	}

	/* Succeeded: the form takes the operands. */
	return 1;
}

/*
 * Returns the number of bytes an immediate or a relative displacement occupies, 0 for any other operand.
 */
static unsigned
x64_immediate_size(
	unsigned form_operand)
{
	/* One byte for the 8-bit immediates and the rel8 field. */
	if (form_operand == X64F_IMM8 ||
	    form_operand == X64F_IMM8U ||
	    form_operand == X64F_IMM8W ||
	    form_operand == X64F_IMM8L ||
	    form_operand == X64F_REL8)
		return 1;

	/* Two bytes for the 16-bit immediate. */
	if (form_operand == X64F_IMM16)
		return 2;

	/* Four bytes for the 32-bit immediates and the rel32 field. */
	if (form_operand == X64F_IMM32 || form_operand == X64F_IMM32U || form_operand == X64F_REL32)
		return 4;

	/* Eight bytes for the 64-bit immediate. */
	if (form_operand == X64F_IMM64)
		return 8;

	/* Not an immediate. */
	return 0;
}

/*
 * Records the field of an instruction that a symbol will fill.
 */
static void
x64_add_fixup(
	struct x64_encoded *out,
	unsigned offset,
	unsigned size,
	int pc_relative,
	uint32_t type,
	const struct as_expr *expr)
{
	struct x64_enc_fixup *fixup;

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
}

/*
 * Chooses the relocation type of a displacement that holds a symbol: 0, or a negative X64_ERR_* code.
 *
 * Values referenced: [X64] 4.4.1 Table 4.9 (PC32, 32S, GOTPCREL), and [TLS] 4
 * (GOTTPOFF, TLSGD and TLSLD are PC-relative through a RIP base; TPOFF32 and
 * DTPOFF32 are plain 32-bit offsets).
 */
static int
x64_displacement_type(
	const struct as_expr *expr,
	int rip_relative,
	uint32_t *type)
{
	/* With a RIP base the displacement counts from the next instruction. */
	if (rip_relative) {
		switch (expr->modifier) {
		case 0:
			*type = ZC_R_X86_64_PC32;
			return 0;

		case X64_MODIFIER_GOTPCREL:
			*type = ZC_R_X86_64_GOTPCREL;
			return 0;

		case X64_MODIFIER_GOTTPOFF:
			*type = ZC_R_X86_64_GOTTPOFF;
			return 0;

		case X64_MODIFIER_TLSGD:
			*type = ZC_R_X86_64_TLSGD;
			return 0;

		case X64_MODIFIER_TLSLD:
			*type = ZC_R_X86_64_TLSLD;
			return 0;

		default:
			break;
		}
		return X64_ERR_MODIFIER;
	}

	/* Without one the displacement is a sign-extended 32-bit address or offset. */
	switch (expr->modifier) {
	case 0:
		*type = ZC_R_X86_64_32S;
		return 0;

	case X64_MODIFIER_TPOFF:
		*type = ZC_R_X86_64_TPOFF32;
		return 0;

	case X64_MODIFIER_DTPOFF:
		*type = ZC_R_X86_64_DTPOFF32;
		return 0;

	default:
		break;
	}

	/* The other modifiers need a RIP base. */
	return X64_ERR_MODIFIER;
}

/*
 * Writes the immediates or the relative displacement of an instruction, with a fixup for a symbol.
 *
 * Returns 0, or a negative X64_ERR_* code.
 */
static int
x64_emit_immediate(
	struct x64_encoded *body,
	const struct x64_form *form,
	const struct x64_asm_inst *inst)
{
	const struct x64_asm_operand *operand;
	unsigned form_operand;
	unsigned size;
	unsigned next;
	uint32_t type;
	int symbolic;

	/* Takes the operand and the size of the field from the form. */
	operand = &inst->op[form->imm_operand];
	form_operand = form->operands[form->imm_operand];
	size = x64_immediate_size(form_operand);
	symbolic = x64_is_symbolic(&operand->expr);

	/*
	 * A branch target is always a PC-relative field with a fixup.  A call, a jump and a conditional jump may all go to
	 * a function of another object, so each has the type that may go through the PLT, with @PLT written or not.  A
	 * branch to a place at a distance from a symbol goes to no function: the same distance from the PLT entry would be
	 * another place, so the type is one that the linker cannot send there.
	 */
	if (form_operand == X64F_REL32) {
		if (operand->expr.modifier != 0 && operand->expr.modifier != X64_MODIFIER_PLT)
			return X64_ERR_MODIFIER;
		type = ZC_R_X86_64_PLT32;
		if (operand->expr.modifier == 0 && operand->expr.value != 0)
			type = ZC_R_X86_64_PC32;
		x64_add_fixup(body, body->length, size, 1, type, &operand->expr);
		x64_put_bytes(body, 0, size);
		return 0;
	}

	/* The displacement of 8 bits is PC-relative too, and takes no modifier. */
	if (form_operand == X64F_REL8) {
		if (operand->expr.modifier != 0)
			return X64_ERR_MODIFIER;
		x64_add_fixup(body, body->length, size, 1, ZC_R_X86_64_PC8, &operand->expr);
		x64_put_bytes(body, 0, size);
		return 0;
	}

	/* A constant is written as it is; its low bytes are what an operand of that size holds. */
	if (!symbolic) {
		x64_put_bytes(body, (uint64_t)operand->expr.value, size);

		/* enter has a second immediate, which follows the first; it is always a constant. */
		next = (unsigned)form->imm_operand + 1;
		if (next >= form->operand_count)
			return 0;
		size = x64_immediate_size(form->operands[next]);
		if (size != 0)
			x64_put_bytes(body, (uint64_t)inst->op[next].expr.value, size);
		return 0;
	}

	/* A symbol leaves the field zero and asks for a relocation by the field's width. */
	type = ZC_R_X86_64_32S;
	if (form_operand == X64F_IMM32U)
		type = ZC_R_X86_64_32;
	if (form_operand == X64F_IMM32 && form->rex_w == 0 && strcmp(form->mnemonic, "pushq") != 0) {
		/* The operand is 32 bits wide, so the value is not sign-extended and a 32-bit address is zero-extended. */
		type = ZC_R_X86_64_32;
	}
	if (form_operand == X64F_IMM64)
		type = ZC_R_X86_64_64;
	if (form_operand == X64F_IMM32) {
		if (operand->expr.modifier == X64_MODIFIER_TPOFF)
			type = ZC_R_X86_64_TPOFF32;
		if (operand->expr.modifier == X64_MODIFIER_DTPOFF)
			type = ZC_R_X86_64_DTPOFF32;
	}
	x64_add_fixup(body, body->length, size, 0, type, &operand->expr);
	x64_put_bytes(body, 0, size);

	/* Succeeded: the immediate is written. */
	return 0;
}

/*
 * Returns the message of a negative X64_ERR_* code.
 */
static const char *
x64_error_message(
	int code)
{
	/* Names what went wrong in the encoding of an operand. */
	switch (code) {
	case X64_ERR_MEMORY:
		return "invalid memory operand";

	case X64_ERR_DISPLACEMENT:
		return "displacement does not fit in 32 bits";

	case X64_ERR_MODIFIER:
		return "relocation modifier not allowed in this operand";

	default:
		break;
	}

	/* A code this function does not know. */
	return "cannot encode the operand";
}

/*
 * Finds a register by name (written without the '%'), in any case, as LLVM and GNU as read it.
 */
static const struct x64_register_name *
x64_register_lookup(
	const char *text,
	size_t length)
{
	const struct x64_register_name *entry;
	char name[16];
	int matches;

	/* No register has a name this long. */
	if (length >= sizeof(name))
		return NULL;
	memcpy(name, text, length);
	name[length] = '\0';

	/* Compares the whole name against each row. */
	for (entry = x64_register_names;
	     entry->name != NULL;
	     entry++) {
		matches = x64_names_equal_folded(name, entry->name);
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
x64_condition_lookup(
	const char *text,
	unsigned *code)
{
	const struct x64_condition_name *entry;
	int different;

	/* Looks the name up among the conditions and their aliases. */
	for (entry = x64_condition_aliases;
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
x64_names_equal_folded(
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
x64_read_register_token(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const struct x64_register_name **entry)
{
	struct as_token token;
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

	/* Finds the register in the table. */
	*entry = x64_register_lookup(token.text, token.length);
	if (*entry == NULL) {
		zc_error(as_diag(ctx), as_location(ctx), "unknown register '%%%.*s'", (int)token.length, token.text);
		return -1;
	}

	/* Succeeded: the register is found. */
	return 0;
}

/*
 * Parses a register operand whose name has been read: general, XMM or x87.
 */
static int
x64_parse_register(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	const char *name,
	struct x64_asm_operand *operand)
{
	const struct x64_register_name *entry;
	struct as_token token;
	size_t length;
	int matches;
	int accepted;
	int status;

	/* An x87 register is st or st(i). */
	matches = x64_names_equal_folded(name, "st");
	if (matches) {
		operand->kind = X64_OPD_REG;
		operand->size = X64_SIZE_X87;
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

	/* Finds the name in the table. */
	length = strlen(name);
	entry = x64_register_lookup(name, length);
	if (entry == NULL) {
		zc_error(as_diag(ctx), as_location(ctx), "unknown register '%%%s'", name);
		return -1;
	}

	/* The instruction pointer is only the base of a memory operand. */
	if (entry->reg == X64_RIP) {
		zc_error(as_diag(ctx), as_location(ctx), "%%%s is only valid as the base of a memory operand", name);
		return -1;
	}

	/* Takes the register and its size. */
	operand->kind = X64_OPD_REG;
	operand->reg = entry->reg;
	operand->size = entry->size;

	/* Succeeded: the register operand is parsed. */
	return 0;
}

/*
 * Parses the registers inside the parentheses of a memory operand: base, index and scale.
 *
 * The opening parenthesis has been read.  Returns 0, or -1 after a diagnostic.
 */
static int
x64_parse_address_registers(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct x64_asm_operand *operand)
{
	const struct x64_register_name *entry;
	struct as_token token;
	unsigned base_size;
	int accepted;
	int is_general;
	int is_index;
	int is_base;
	int status;

	/* The base register, when one is written before the first comma. */
	base_size = 0;
	status = as_lex_peek(lex, &token);
	if (status != 0)
		return -1;
	if (token.kind == AS_TOK_PUNCT && token.punct == '%') {
		status = x64_read_register_token(ctx, lex, &entry);
		if (status != 0)
			return -1;
		operand->base = entry->reg;
		base_size = entry->size;

		/* A base of 32 bits makes a 32-bit address, and the port register in parentheses is kept apart for in and out. */
		is_general = x64_is_gpr(entry->reg);
		is_base = is_general || entry->reg == X64_RIP;
		if (is_base && entry->size == 4) {
			operand->address_size = 4;
		} else if (entry->reg == X64_RDX && entry->size == 2) {
			operand->address_size = 2;
		} else if (!is_base || entry->size != 8) {
			zc_error(as_diag(ctx), as_location(ctx), "the base of a memory operand must be a 64-bit or 32-bit register, %%rip or %%eip");
			return -1;
		}
	}

	/* The index register and its scale follow a comma. */
	accepted = as_lex_accept(lex, ',');
	if (accepted) {
		status = x64_read_register_token(ctx, lex, &entry);
		if (status != 0)
			return -1;
		is_general = x64_is_gpr(entry->reg);
		is_index = is_general;
		if (entry->size != 8 && entry->size != 4)
			is_index = 0;
		if (entry->reg == X64_RSP)
			is_index = 0;
		if (!is_index) {
			zc_error(as_diag(ctx), as_location(ctx), "the index of a memory operand must be a 64-bit or 32-bit register other than %%rsp and %%esp");
			return -1;
		}

		/* One prefix gives the size of the whole address, so the base and the index have the same. */
		if (operand->base != CG_REG_NONE && entry->size != base_size) {
			zc_error(as_diag(ctx), as_location(ctx), "the base and the index of a memory operand must have the same size");
			return -1;
		}
		operand->index = entry->reg;
		if (entry->size == 4)
			operand->address_size = 4;

		/* The scale is 1, 2, 4 or 8, and 1 when not written. */
		accepted = as_lex_accept(lex, ',');
		if (accepted) {
			status = as_lex_next(lex, &token);
			if (status != 0)
				return -1;
			if (token.kind != AS_TOK_NUMBER || (token.number != 1 && token.number != 2 && token.number != 4 && token.number != 8)) {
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

	/* An instruction pointer base cannot have an index. */
	if (operand->base == X64_RIP && operand->index != CG_REG_NONE) {
		zc_error(as_diag(ctx), as_location(ctx), "a memory operand based on the instruction pointer cannot have an index");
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
x64_parse_memory(
	struct as_ctx *ctx,
	struct as_lexer *lex,
	struct x64_asm_operand *operand)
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
		status = x64_parse_address_registers(ctx, lex, operand);
		if (status != 0)
			return -1;
	}

	/* No displacement written is the constant 0. */
	if (!has_displacement) {
		operand->expr.is_constant = 1;
		operand->expr.value = 0;
	}

	/* An expression alone is a branch target, unless a segment override made it an address. */
	operand->kind = X64_OPD_MEM;
	if (!has_parentheses && operand->segment == 0)
		operand->kind = X64_OPD_TARGET;

	/* Succeeded: the memory operand or target is parsed. */
	return 0;
}

/*
 * Tells whether a name is one of the names of a list ended by NULL.
 */
static int
x64_name_listed(
	const char *name,
	const char *const *list)
{
	unsigned index;
	int different;

	/* Compares the name with each name of the list. */
	for (index = 0;
	     list[index] != NULL;
	     index++) {
		different = strcmp(name, list[index]);
		if (different == 0)
			return 1;
	}

	/* The name is not in the list. */
	return 0;
}
