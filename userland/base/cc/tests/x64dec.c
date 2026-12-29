/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The independent x86_64 decoder of the round-trip tests, written from the
 * instruction set reference without reading the encoder.
 *
 * The decoder follows the opcode maps of the manual: the legacy prefixes and
 * REX are read first, then the opcode byte (one byte, or 0F and a second byte)
 * selects a row of a table, and for a group opcode the /digit of the ModRM
 * byte does too.  The tables are keyed by the opcode byte, where the
 * encoder's table is keyed by mnemonic, so that a slip copied between the two
 * is unlikely.  The x87 escapes D8 to DF have a table of their own, keyed by
 * the escape byte, whether the ModRM byte names memory, and its fields.
 *
 * An instruction is decoded to the same normalized form the encoder takes:
 * the AT&T spelling with its size suffix, the operands source first, a
 * memory operand as base, index, scale and displacement, a branch target as
 * the displacement written in the bytes.  The encodings a compiler does not
 * write are read too when they mean the same as an encodable form (a shift
 * by one in D0 and D1, a register-to-register ALU operation in the RM
 * direction, the accumulator forms, the 8-bit jumps).
 *
 * What is refused: an instruction outside the subset the assembler knows, a
 * prefix the instruction does not take (a mandatory prefix of another
 * instruction, an operand-size prefix where the size is fixed, lock without
 * a memory destination that takes it, a segment or address-size prefix without
 * a memory operand), REX.W
 * where the instruction has no 64-bit form, REX.R in a group (where the reg
 * field is the opcode extension), the high byte registers ah, ch, dh and bh,
 * more than 15 bytes, and a byte string that ends inside an instruction.
 * REX.X and REX.B that the instruction does not use are ignored, as the
 * processor does.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "x86_64/x64.h"
#include "tests/x64dec.h"

/* The /digit field of an entry that takes any digit (an entry outside the groups). */
#define X64DEC_ANY_DIGIT	(-1)

/* The longest instruction, in bytes, the processor accepts. */
#define X64DEC_MAX_LENGTH	15

/*
 * Which mandatory prefix an entry needs: none, or the one of 66, F3 and F2
 * that is part of the opcode (the scalar and packed SSE forms of one opcode
 * differ by it).
 */
enum x64dec_prefix_class {
	X64DEC_P_NONE,
	X64DEC_P_66,
	X64DEC_P_F3,
	X64DEC_P_F2
};

/*
 * How the operand size of an entry is chosen: by the prefix 66 and REX.W, or fixed.
 */
enum x64dec_size_class {
	X64DEC_Z_NONE,		/* no operand size: no 66, no REX.W */
	X64DEC_Z_B,		/* 8 bits: no 66, no REX.W */
	X64DEC_Z_V,		/* 16 bits with 66, 64 with REX.W, otherwise 32 */
	X64DEC_Z_V32,		/* 64 with REX.W, otherwise 32; no 66 */
	X64DEC_Z_Q,		/* 64: REX.W is required */
	X64DEC_Z_W64		/* 64 by default (push, pop, call, jmp): no 66, no REX.W */
};

/*
 * How the operands of an entry are read: which fields of the instruction, and in what order.
 */
enum x64dec_shape {
	X64DEC_S_NONE,		/* no operand */
	X64DEC_S_MR,		/* reg, r/m */
	X64DEC_S_RM,		/* r/m, reg */
	X64DEC_S_MI,		/* imm (the size of the operation, 32 bits for 64), r/m */
	X64DEC_S_MI8,		/* imm8 sign-extended, r/m */
	X64DEC_S_ACC_I,		/* imm, the accumulator */
	X64DEC_S_E,		/* r/m */
	X64DEC_S_E_INDIRECT,	/* *r/m (call and jmp) */
	X64DEC_S_E_I8U,		/* imm8 unsigned, r/m (a shift count) */
	X64DEC_S_E_ONE,		/* $1, r/m (a shift by one) */
	X64DEC_S_E_CL,		/* %cl, r/m */
	X64DEC_S_MR_I8U,	/* imm8 unsigned, reg, r/m (a double shift by a count) */
	X64DEC_S_MR_CL,		/* %cl, reg, r/m (a double shift by %cl) */
	X64DEC_S_PLUS_R,	/* the register in the low bits of the opcode */
	X64DEC_S_PLUS_R_ACC,	/* the register in the low bits of the opcode, the accumulator */
	X64DEC_S_MOV_B_IMM,	/* imm8, the register in the low bits of the opcode (B0 to B7) */
	X64DEC_S_MOV_V_IMM,	/* imm16, imm32 or imm64, the register in the low bits (B8 to BF) */
	X64DEC_S_IMUL3,		/* imm, r/m, reg */
	X64DEC_S_IMUL3_I8,	/* imm8 sign-extended, r/m, reg */
	X64DEC_S_REL8,		/* rel8 */
	X64DEC_S_REL32,		/* rel32 */
	X64DEC_S_INT,		/* imm8 unsigned */
	X64DEC_S_SETCC,		/* r/m8 */
	X64DEC_S_X_XM,		/* xmm/m, xmm */
	X64DEC_S_XM_X,		/* xmm, xmm/m */
	X64DEC_S_I2F,		/* r/m (32 or 64), xmm */
	X64DEC_S_F2I,		/* xmm/m, reg (32 or 64) */
	X64DEC_S_MOVQ_TO_X,	/* r/m64, xmm */
	X64DEC_S_MOVQ_FROM_X,	/* xmm, r/m64 */
	X64DEC_S_MOVX		/* r/m of the source size, reg of the operation size (movzx, movsx, movslq) */
};

/* The suffix of the size of the operation is appended to the name. */
#define X64DEC_F_SUFFIX		0x01U

/* The lock prefix is accepted, with a memory operand. */
#define X64DEC_F_LOCK		0x02U

/* The ModRM byte must name memory (lea, cmpxchg8b). */
#define X64DEC_F_MEM_ONLY	0x04U

/* The condition name of the low bits of the opcode is appended to the name (jcc, setcc, cmovcc), before a size suffix. */
#define X64DEC_F_CONDITION	0x08U

/* The name is the stem, the letter of the source size, then the letter of the operation size (movzbl). */
#define X64DEC_F_MOVX_NAME	0x10U

/* The name is cltd, and cqto when the operation size is 64 bits. */
#define X64DEC_F_CQTO		0x20U

/* The mandatory F3 is a repeat prefix the programmer writes, as in "rep ret". */
#define X64DEC_F_REP		0x40U

/* The name is cmpxchg8b, and cmpxchg16b when the operation size is 64 bits. */
#define X64DEC_F_CMPXCHG16B	0x80U

/*
 * One row of the opcode map: how one opcode byte (a run of them when the low bits are an operand), with its /digit and mandatory prefix, is read.
 */
struct x64dec_entry {
	unsigned char opcode;		/* the opcode byte, or the first of a run */
	unsigned char span;		/* how many consecutive opcode bytes share the row */
	signed char digit;		/* the /digit of the ModRM reg field, or X64DEC_ANY_DIGIT */
	unsigned char prefix;		/* enum x64dec_prefix_class */
	unsigned char size_class;	/* enum x64dec_size_class */
	unsigned char shape;		/* enum x64dec_shape */
	unsigned char flags;		/* X64DEC_F_* */
	unsigned char source_size;	/* bytes of the r/m operand for X64DEC_S_MOVX */
	const char *name;
};

/*
 * One row of the x87 escape maps: an instruction of an escape byte with the
 * ModRM byte naming memory (the nnn field selects it), or naming a register
 * (the nnn field and the stack register in the low bits, or the whole byte).
 */
struct x64dec_x87_entry {
	unsigned char escape;		/* D8 to DF */
	unsigned char is_register;	/* 0: ModRM below C0, memory; 1: ModRM C0 and above */
	unsigned char digit;		/* the nnn field */
	signed char low;		/* the low three bits when they are fixed, or -1 for the stack register number */
	unsigned char count;		/* register operands: 0 none, 1 st(i), 2 st(i) and st */
	const char *name;
};

/*
 * The state of one decode: the bytes, the position, the prefixes and REX, and the ModRM byte.
 */
struct x64dec_state {
	const unsigned char *bytes;
	size_t length;
	size_t position;
	int lock;			/* a prefix F0 was read */
	unsigned segment;		/* the X64_SEGMENT_* of a prefix 26, 2E, 36, 3E, 64 or 65, or 0 */
	int address_size_prefix;	/* a prefix 67 was read */
	int operand_size_prefix;	/* a prefix 66 was read */
	int rep;			/* a prefix F3 was read */
	int repne;			/* a prefix F2 was read */
	int rex_present;		/* a REX byte was read (any of 40 to 4F) */
	unsigned rex_w;
	unsigned rex_r;
	unsigned rex_x;
	unsigned rex_b;
	unsigned mod;
	unsigned reg_field;		/* the reg field without REX.R */
	unsigned rm_field;		/* the rm field without REX.B */
	struct x64_asm_operand memory;	/* mod not 3: the decoded memory operand */
};

/*
 * The names of the sixteen conditions of jcc, setcc and cmovcc, indexed by the low four bits of the opcode.
 *
 * Values referenced: [SDM2] Appendix B "Instruction Formats and Encodings", Table B-10 "Encodings of Conditional Test (tttn) Field": O, NO, B, NB, E, NE, BE, NBE, S, NS, P, NP, L, NL, LE, NLE.
 */
static const char *const x64dec_conditions[16] = {
	"o", "no", "b", "ae", "e", "ne", "be", "a",
	"s", "ns", "p", "np", "l", "ge", "le", "g"
};

/*
 * The instructions of the one-byte opcode map with no /digit.
 *
 * Values referenced: [SDM2] Appendix A "Opcode Map", A.3 Table A-2 "One-byte Opcode Map: (00H - F7H)" and the addressing and operand codes of A.2 (Eb, Ev, Gb, Gv, Ib, Iz, Jb, Jz, M); the immediate sizes and the default 64-bit operand size of push, pop, call and jmp from Chapter 2 and the pages of the instructions.
 */
static const struct x64dec_entry x64dec_one_byte_map[] = {
	/* ADD (00 to 05): Eb,Gb; Ev,Gv; Gb,Eb; Gv,Ev; AL,Ib; rAX,Iz. */
	{ 0x00, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "add" },
	{ 0x01, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "add" },
	{ 0x02, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "add" },
	{ 0x03, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "add" },
	{ 0x04, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "add" },
	{ 0x05, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "add" },

	/* OR (08 to 0D). */
	{ 0x08, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "or" },
	{ 0x09, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "or" },
	{ 0x0A, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "or" },
	{ 0x0B, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "or" },
	{ 0x0C, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "or" },
	{ 0x0D, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "or" },

	/* ADC (10 to 15). */
	{ 0x10, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "adc" },
	{ 0x11, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "adc" },
	{ 0x12, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "adc" },
	{ 0x13, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "adc" },
	{ 0x14, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "adc" },
	{ 0x15, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "adc" },

	/* SBB (18 to 1D). */
	{ 0x18, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "sbb" },
	{ 0x19, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "sbb" },
	{ 0x1A, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "sbb" },
	{ 0x1B, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "sbb" },
	{ 0x1C, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "sbb" },
	{ 0x1D, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "sbb" },

	/* AND (20 to 25). */
	{ 0x20, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "and" },
	{ 0x21, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "and" },
	{ 0x22, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "and" },
	{ 0x23, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "and" },
	{ 0x24, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "and" },
	{ 0x25, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "and" },

	/* SUB (28 to 2D). */
	{ 0x28, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "sub" },
	{ 0x29, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "sub" },
	{ 0x2A, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "sub" },
	{ 0x2B, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "sub" },
	{ 0x2C, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "sub" },
	{ 0x2D, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "sub" },

	/* XOR (30 to 35). */
	{ 0x30, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "xor" },
	{ 0x31, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "xor" },
	{ 0x32, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "xor" },
	{ 0x33, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "xor" },
	{ 0x34, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "xor" },
	{ 0x35, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "xor" },

	/* CMP (38 to 3D): no lock, the destination is only read. */
	{ 0x38, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MR, X64DEC_F_SUFFIX, 0, "cmp" },
	{ 0x39, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX, 0, "cmp" },
	{ 0x3A, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "cmp" },
	{ 0x3B, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "cmp" },
	{ 0x3C, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "cmp" },
	{ 0x3D, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "cmp" },

	/* PUSH r64 (50 to 57) and POP r64 (58 to 5F). */
	{ 0x50, 8, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_W64, X64DEC_S_PLUS_R, X64DEC_F_SUFFIX, 0, "push" },
	{ 0x58, 8, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_W64, X64DEC_S_PLUS_R, X64DEC_F_SUFFIX, 0, "pop" },

	/* MOVSXD Gv,Ed (63) with REX.W. */
	{ 0x63, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_Q, X64DEC_S_MOVX, 0, 4, "movslq" },

	/* IMUL Gv,Ev,Iz (69) and IMUL Gv,Ev,Ib (6B). */
	{ 0x69, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_IMUL3, X64DEC_F_SUFFIX, 0, "imul" },
	{ 0x6B, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_IMUL3_I8, X64DEC_F_SUFFIX, 0, "imul" },

	/* Jcc Jb (70 to 7F). */
	{ 0x70, 16, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_REL8, X64DEC_F_CONDITION, 0, "j" },

	/* TEST Eb,Gb and Ev,Gv (84, 85); XCHG Eb,Gb and Ev,Gv (86, 87), which lock themselves. */
	{ 0x84, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MR, X64DEC_F_SUFFIX, 0, "test" },
	{ 0x85, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX, 0, "test" },
	{ 0x86, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "xchg" },
	{ 0x87, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "xchg" },

	/* MOV Eb,Gb; Ev,Gv; Gb,Eb; Gv,Ev (88 to 8B) and LEA Gv,M (8D). */
	{ 0x88, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MR, X64DEC_F_SUFFIX, 0, "mov" },
	{ 0x89, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX, 0, "mov" },
	{ 0x8A, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "mov" },
	{ 0x8B, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "mov" },
	{ 0x8D, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V32, X64DEC_S_RM, X64DEC_F_SUFFIX | X64DEC_F_MEM_ONLY, 0, "lea" },

	/* NOP (90) and PAUSE (F3 90). */
	{ 0x90, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_NONE, 0, 0, "nop" },
	{ 0x90, 1, X64DEC_ANY_DIGIT, X64DEC_P_F3, X64DEC_Z_NONE, X64DEC_S_NONE, 0, 0, "pause" },

	/* XCHG rCX to rDI, rAX (91 to 97). */
	{ 0x91, 7, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_PLUS_R_ACC, X64DEC_F_SUFFIX, 0, "xchg" },

	/* CWD/CDQ/CQO (99) as the AT&T cltd and, with REX.W, cqto. */
	{ 0x99, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V32, X64DEC_S_NONE, X64DEC_F_CQTO, 0, "cltd" },

	/* TEST AL,Ib and rAX,Iz (A8, A9). */
	{ 0xA8, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "test" },
	{ 0xA9, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_ACC_I, X64DEC_F_SUFFIX, 0, "test" },

	/* MOV r8,Ib (B0 to B7) and MOV r,Iv (B8 to BF). */
	{ 0xB0, 8, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MOV_B_IMM, X64DEC_F_SUFFIX, 0, "mov" },
	{ 0xB8, 8, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MOV_V_IMM, X64DEC_F_SUFFIX, 0, "mov" },

	/* RET (C3), plain and with the repeat prefix some processors want at a branch target, INT3 (CC) and INT Ib (CD). */
	{ 0xC3, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_NONE, 0, 0, "ret" },
	{ 0xC3, 1, X64DEC_ANY_DIGIT, X64DEC_P_F3, X64DEC_Z_NONE, X64DEC_S_NONE, X64DEC_F_REP, 0, "ret" },
	{ 0xCC, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_NONE, 0, 0, "int3" },
	{ 0xCD, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_INT, 0, 0, "int" },

	/* LOOPNE, LOOPE, LOOP and JRCXZ with Jb (E0 to E3). */
	{ 0xE0, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_REL8, 0, 0, "loopne" },
	{ 0xE1, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_REL8, 0, 0, "loope" },
	{ 0xE2, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_REL8, 0, 0, "loop" },
	{ 0xE3, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_REL8, 0, 0, "jrcxz" },

	/* CALL Jz (E8), JMP Jz (E9) and JMP Jb (EB). */
	{ 0xE8, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_REL32, 0, 0, "call" },
	{ 0xE9, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_REL32, 0, 0, "jmp" },
	{ 0xEB, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_REL8, 0, 0, "jmp" },

	/* CMC (F5), CLC (F8) and STC (F9). */
	{ 0xF5, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_NONE, 0, 0, "cmc" },
	{ 0xF8, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_NONE, 0, 0, "clc" },
	{ 0xF9, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_NONE, 0, 0, "stc" }
};

/*
 * XCHG r8, rAX, which is 90 with REX.B: the one opcode byte whose instruction REX.B changes.
 *
 * Values referenced: [SDM2] Chapter 2.2.1.2 and the page of XCHG (90+rw, 90+rd, REX.W + 90+rd).
 */
static const struct x64dec_entry x64dec_exchange_r8 = {
	0x90, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_PLUS_R_ACC, X64DEC_F_SUFFIX, 0, "xchg"
};

/*
 * The instructions of the one-byte opcode map that the ModRM reg field (/digit) selects: the immediate groups, the shifts and rotates, the unary group, POP to r/m, MOV with an immediate, and the indirect call and jump.
 *
 * Values referenced: [SDM2] Appendix A, A.4 Table A-6 "Opcode Extensions for One- and Two-byte Opcodes by Group Number": Group 1 (80, 81, 83), Group 1A (8F), Group 2 (C0, C1, D0 to D3), Group 3 (F6, F7), Group 11 (C6, C7), Group 5 (FF).  INC, DEC, PUSH r/m and the far call and jump are outside the subset.
 */
static const struct x64dec_entry x64dec_group_map[] = {
	/* Group 1: Eb,Ib (80), Ev,Iz (81), Ev,Ib (83) with ADD, OR, ADC, SBB, AND, SUB, XOR, CMP. */
	{ 0x80, 1, 0, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "add" },
	{ 0x80, 1, 1, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "or" },
	{ 0x80, 1, 2, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "adc" },
	{ 0x80, 1, 3, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "sbb" },
	{ 0x80, 1, 4, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "and" },
	{ 0x80, 1, 5, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "sub" },
	{ 0x80, 1, 6, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "xor" },
	{ 0x80, 1, 7, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MI, X64DEC_F_SUFFIX, 0, "cmp" },
	{ 0x81, 1, 0, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "add" },
	{ 0x81, 1, 1, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "or" },
	{ 0x81, 1, 2, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "adc" },
	{ 0x81, 1, 3, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "sbb" },
	{ 0x81, 1, 4, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "and" },
	{ 0x81, 1, 5, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "sub" },
	{ 0x81, 1, 6, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "xor" },
	{ 0x81, 1, 7, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI, X64DEC_F_SUFFIX, 0, "cmp" },
	{ 0x83, 1, 0, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI8, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "add" },
	{ 0x83, 1, 1, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI8, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "or" },
	{ 0x83, 1, 2, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI8, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "adc" },
	{ 0x83, 1, 3, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI8, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "sbb" },
	{ 0x83, 1, 4, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI8, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "and" },
	{ 0x83, 1, 5, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI8, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "sub" },
	{ 0x83, 1, 6, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI8, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "xor" },
	{ 0x83, 1, 7, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI8, X64DEC_F_SUFFIX, 0, "cmp" },

	/* Group 1A: POP Ev (8F /0), 64 bits. */
	{ 0x8F, 1, 0, X64DEC_P_NONE, X64DEC_Z_W64, X64DEC_S_E, X64DEC_F_SUFFIX, 0, "pop" },

	/* Group 2: rotates and shifts by Ib (C0, C1), by 1 (D0, D1) and by CL (D2, D3): ROL (/0), ROR (/1), RCL (/2), RCR (/3), SHL (/4), SHR (/5), SAR (/7). */
	{ 0xC0, 1, 0, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "rol" },
	{ 0xC0, 1, 1, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "ror" },
	{ 0xC0, 1, 2, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "rcl" },
	{ 0xC0, 1, 3, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "rcr" },
	{ 0xC0, 1, 4, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "shl" },
	{ 0xC0, 1, 5, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "shr" },
	{ 0xC0, 1, 7, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "sar" },
	{ 0xC1, 1, 0, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "rol" },
	{ 0xC1, 1, 1, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "ror" },
	{ 0xC1, 1, 2, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "rcl" },
	{ 0xC1, 1, 3, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "rcr" },
	{ 0xC1, 1, 4, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "shl" },
	{ 0xC1, 1, 5, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "shr" },
	{ 0xC1, 1, 7, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "sar" },
	{ 0xD0, 1, 0, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "rol" },
	{ 0xD0, 1, 1, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "ror" },
	{ 0xD0, 1, 2, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "rcl" },
	{ 0xD0, 1, 3, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "rcr" },
	{ 0xD0, 1, 4, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "shl" },
	{ 0xD0, 1, 5, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "shr" },
	{ 0xD0, 1, 7, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "sar" },
	{ 0xD1, 1, 0, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "rol" },
	{ 0xD1, 1, 1, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "ror" },
	{ 0xD1, 1, 2, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "rcl" },
	{ 0xD1, 1, 3, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "rcr" },
	{ 0xD1, 1, 4, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "shl" },
	{ 0xD1, 1, 5, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "shr" },
	{ 0xD1, 1, 7, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_ONE, X64DEC_F_SUFFIX, 0, "sar" },
	{ 0xD2, 1, 0, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "rol" },
	{ 0xD2, 1, 1, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "ror" },
	{ 0xD2, 1, 2, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "rcl" },
	{ 0xD2, 1, 3, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "rcr" },
	{ 0xD2, 1, 4, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "shl" },
	{ 0xD2, 1, 5, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "shr" },
	{ 0xD2, 1, 7, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "sar" },
	{ 0xD3, 1, 0, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "rol" },
	{ 0xD3, 1, 1, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "ror" },
	{ 0xD3, 1, 2, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "rcl" },
	{ 0xD3, 1, 3, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "rcr" },
	{ 0xD3, 1, 4, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "shl" },
	{ 0xD3, 1, 5, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "shr" },
	{ 0xD3, 1, 7, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_CL, X64DEC_F_SUFFIX, 0, "sar" },

	/* Group 3: TEST Eb,Ib and Ev,Iz (/0), NOT (/2), NEG (/3), MUL (/4), IMUL (/5); DIV (/6) and IDIV (/7) of 32 and 64 bits. */
	{ 0xF6, 1, 0, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MI, X64DEC_F_SUFFIX, 0, "test" },
	{ 0xF6, 1, 2, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "not" },
	{ 0xF6, 1, 3, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "neg" },
	{ 0xF6, 1, 4, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E, X64DEC_F_SUFFIX, 0, "mul" },
	{ 0xF6, 1, 5, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_E, X64DEC_F_SUFFIX, 0, "imul" },
	{ 0xF7, 1, 0, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI, X64DEC_F_SUFFIX, 0, "test" },
	{ 0xF7, 1, 2, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "not" },
	{ 0xF7, 1, 3, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "neg" },
	{ 0xF7, 1, 4, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E, X64DEC_F_SUFFIX, 0, "mul" },
	{ 0xF7, 1, 5, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E, X64DEC_F_SUFFIX, 0, "imul" },
	{ 0xF7, 1, 6, X64DEC_P_NONE, X64DEC_Z_V32, X64DEC_S_E, X64DEC_F_SUFFIX, 0, "div" },
	{ 0xF7, 1, 7, X64DEC_P_NONE, X64DEC_Z_V32, X64DEC_S_E, X64DEC_F_SUFFIX, 0, "idiv" },

	/* Group 11: MOV Eb,Ib (C6) and MOV Ev,Iz (C7), /0 only. */
	{ 0xC6, 1, 0, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MI, X64DEC_F_SUFFIX, 0, "mov" },
	{ 0xC7, 1, 0, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MI, X64DEC_F_SUFFIX, 0, "mov" },

	/* Group 5: CALL (/2) and JMP (/4) through Ev, 64 bits. */
	{ 0xFF, 1, 2, X64DEC_P_NONE, X64DEC_Z_W64, X64DEC_S_E_INDIRECT, 0, 0, "call" },
	{ 0xFF, 1, 4, X64DEC_P_NONE, X64DEC_Z_W64, X64DEC_S_E_INDIRECT, 0, 0, "jmp" }
};

/*
 * The instructions of the two-byte opcode map (the prefix 0F), including the SSE instructions whose mandatory prefix (none, 66, F3 or F2) belongs to the opcode.
 *
 * Values referenced: [SDM2] Appendix A, A.3 Table A-3 "Two-byte Opcode Map: 00H - 77H (First Byte is 0FH)" and its continuation for 80H - FFH, with the pfx columns for the mandatory prefixes; the operand codes Vss, Vsd, Wss, Wsd, Ey, Gy, Ev, Eb, Gv, Mb, Mw of A.2; Table A-6 Group 8 for 0F BA, Group 9 for 0F C7 (CMPXCHG8B, and CMPXCHG16B with REX.W) and Group 15 for 0F AE (MFENCE is 0F AE with the ModRM byte F0).
 */
static const struct x64dec_entry x64dec_two_byte_map[] = {
	/* SYSCALL (05) and UD2 (0B). */
	{ 0x05, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_NONE, 0, 0, "syscall" },
	{ 0x0B, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_NONE, 0, 0, "ud2" },

	/* MOVSS (F3 10, load; F3 11, store) and MOVSD (F2 10, F2 11). */
	{ 0x10, 1, X64DEC_ANY_DIGIT, X64DEC_P_F3, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "movss" },
	{ 0x10, 1, X64DEC_ANY_DIGIT, X64DEC_P_F2, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "movsd" },
	{ 0x11, 1, X64DEC_ANY_DIGIT, X64DEC_P_F3, X64DEC_Z_NONE, X64DEC_S_XM_X, 0, 0, "movss" },
	{ 0x11, 1, X64DEC_ANY_DIGIT, X64DEC_P_F2, X64DEC_Z_NONE, X64DEC_S_XM_X, 0, 0, "movsd" },

	/* MOVAPS (28 load, 29 store). */
	{ 0x28, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "movaps" },
	{ 0x29, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_XM_X, 0, 0, "movaps" },

	/* CVTSI2SS (F3 2A) and CVTSI2SD (F2 2A): the source is r/m32, or r/m64 with REX.W. */
	{ 0x2A, 1, X64DEC_ANY_DIGIT, X64DEC_P_F3, X64DEC_Z_V32, X64DEC_S_I2F, X64DEC_F_SUFFIX, 0, "cvtsi2ss" },
	{ 0x2A, 1, X64DEC_ANY_DIGIT, X64DEC_P_F2, X64DEC_Z_V32, X64DEC_S_I2F, X64DEC_F_SUFFIX, 0, "cvtsi2sd" },

	/* CVTTSS2SI (F3 2C) and CVTTSD2SI (F2 2C): the destination is r32, or r64 with REX.W. */
	{ 0x2C, 1, X64DEC_ANY_DIGIT, X64DEC_P_F3, X64DEC_Z_V32, X64DEC_S_F2I, X64DEC_F_SUFFIX, 0, "cvttss2si" },
	{ 0x2C, 1, X64DEC_ANY_DIGIT, X64DEC_P_F2, X64DEC_Z_V32, X64DEC_S_F2I, X64DEC_F_SUFFIX, 0, "cvttsd2si" },

	/* UCOMISS (2E) and UCOMISD (66 2E). */
	{ 0x2E, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "ucomiss" },
	{ 0x2E, 1, X64DEC_ANY_DIGIT, X64DEC_P_66, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "ucomisd" },

	/* CMOVcc Gv,Ev (40 to 4F). */
	{ 0x40, 16, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_RM, X64DEC_F_CONDITION | X64DEC_F_SUFFIX, 0, "cmov" },

	/* XORPS (57). */
	{ 0x57, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "xorps" },

	/* ADDSS, ADDSD (58), MULSS, MULSD (59), SUBSS, SUBSD (5C), DIVSS, DIVSD (5E). */
	{ 0x58, 1, X64DEC_ANY_DIGIT, X64DEC_P_F3, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "addss" },
	{ 0x58, 1, X64DEC_ANY_DIGIT, X64DEC_P_F2, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "addsd" },
	{ 0x59, 1, X64DEC_ANY_DIGIT, X64DEC_P_F3, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "mulss" },
	{ 0x59, 1, X64DEC_ANY_DIGIT, X64DEC_P_F2, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "mulsd" },
	{ 0x5C, 1, X64DEC_ANY_DIGIT, X64DEC_P_F3, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "subss" },
	{ 0x5C, 1, X64DEC_ANY_DIGIT, X64DEC_P_F2, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "subsd" },
	{ 0x5E, 1, X64DEC_ANY_DIGIT, X64DEC_P_F3, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "divss" },
	{ 0x5E, 1, X64DEC_ANY_DIGIT, X64DEC_P_F2, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "divsd" },

	/* CVTSS2SD (F3 5A) and CVTSD2SS (F2 5A). */
	{ 0x5A, 1, X64DEC_ANY_DIGIT, X64DEC_P_F3, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "cvtss2sd" },
	{ 0x5A, 1, X64DEC_ANY_DIGIT, X64DEC_P_F2, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "cvtsd2ss" },

	/* MOVQ xmm,r/m64 (66 REX.W 6E) and MOVQ r/m64,xmm (66 REX.W 7E). */
	{ 0x6E, 1, X64DEC_ANY_DIGIT, X64DEC_P_66, X64DEC_Z_Q, X64DEC_S_MOVQ_TO_X, 0, 0, "movq" },
	{ 0x7E, 1, X64DEC_ANY_DIGIT, X64DEC_P_66, X64DEC_Z_Q, X64DEC_S_MOVQ_FROM_X, 0, 0, "movq" },

	/* MOVQ xmm,xmm/m64 (F3 7E) and MOVQ xmm/m64,xmm (66 D6). */
	{ 0x7E, 1, X64DEC_ANY_DIGIT, X64DEC_P_F3, X64DEC_Z_NONE, X64DEC_S_X_XM, 0, 0, "movq" },
	{ 0xD6, 1, X64DEC_ANY_DIGIT, X64DEC_P_66, X64DEC_Z_NONE, X64DEC_S_XM_X, 0, 0, "movq" },

	/* Jcc Jz (80 to 8F) and SETcc Eb (90 to 9F). */
	{ 0x80, 16, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_REL32, X64DEC_F_CONDITION, 0, "j" },
	{ 0x90, 16, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_NONE, X64DEC_S_SETCC, X64DEC_F_CONDITION, 0, "set" },

	/* BT, BTS, BTR, BTC with Ev,Gv (A3, AB, B3, BB) and, in Group 8, with Ev,Ib (BA /4 to /7). */
	{ 0xA3, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX, 0, "bt" },
	{ 0xAB, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "bts" },
	{ 0xB3, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "btr" },
	{ 0xBB, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "btc" },
	{ 0xBA, 1, 4, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_I8U, X64DEC_F_SUFFIX, 0, "bt" },
	{ 0xBA, 1, 5, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_I8U, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "bts" },
	{ 0xBA, 1, 6, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_I8U, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "btr" },
	{ 0xBA, 1, 7, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_E_I8U, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "btc" },

	/* SHLD Ev,Gv,Ib and Ev,Gv,CL (A4, A5); SHRD (AC, AD). */
	{ 0xA4, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR_I8U, X64DEC_F_SUFFIX, 0, "shld" },
	{ 0xA5, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR_CL, X64DEC_F_SUFFIX, 0, "shld" },
	{ 0xAC, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR_I8U, X64DEC_F_SUFFIX, 0, "shrd" },
	{ 0xAD, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR_CL, X64DEC_F_SUFFIX, 0, "shrd" },

	/* BSF and BSR Gv,Ev (BC, BD); BSWAP of 32 and 64 bits (C8 to CF). */
	{ 0xBC, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "bsf" },
	{ 0xBD, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "bsr" },
	{ 0xC8, 8, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V32, X64DEC_S_PLUS_R, X64DEC_F_SUFFIX, 0, "bswap" },

	/* IMUL Gv,Ev (AF). */
	{ 0xAF, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_RM, X64DEC_F_SUFFIX, 0, "imul" },

	/* CMPXCHG Eb,Gb and Ev,Gv (B0, B1); XADD Eb,Gb and Ev,Gv (C0, C1); CMPXCHG8B Mq and CMPXCHG16B Mdq (Group 9, C7 /1). */
	{ 0xB0, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "cmpxchg" },
	{ 0xB1, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "cmpxchg" },
	{ 0xC0, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_B, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "xadd" },
	{ 0xC1, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MR, X64DEC_F_SUFFIX | X64DEC_F_LOCK, 0, "xadd" },
	{ 0xC7, 1, 1, X64DEC_P_NONE, X64DEC_Z_V32, X64DEC_S_E, X64DEC_F_LOCK | X64DEC_F_MEM_ONLY | X64DEC_F_CMPXCHG16B, 0, "cmpxchg8b" },

	/* MOVZX Gv,Eb (B6) and Gv,Ew (B7); MOVSX Gv,Eb (BE) and Gv,Ew (BF). */
	{ 0xB6, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MOVX, X64DEC_F_MOVX_NAME, 1, "movz" },
	{ 0xB7, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V32, X64DEC_S_MOVX, X64DEC_F_MOVX_NAME, 2, "movz" },
	{ 0xBE, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V, X64DEC_S_MOVX, X64DEC_F_MOVX_NAME, 1, "movs" },
	{ 0xBF, 1, X64DEC_ANY_DIGIT, X64DEC_P_NONE, X64DEC_Z_V32, X64DEC_S_MOVX, X64DEC_F_MOVX_NAME, 2, "movs" }
};

/*
 * The instructions of the escape bytes D8 to DF, with the ModRM byte naming memory or a stack register.
 *
 * Values referenced: [SDM2] Appendix A, A.5 Tables A-7 to A-22 (the D8 to DF opcode maps for ModR/M byte within 00H to BFH, and outside), and the operand order of the instruction pages: the register forms are written FADD ST(0), ST(i) in the manual, which is AT&T fadd %st(i), %st.
 */
static const struct x64dec_x87_entry x64dec_x87_map[] = {
	/* D8 outside 00 to BF: FADD (C0 + i), FMUL (C8 + i), FSUB (E0 + i), FDIV (F0 + i), all ST(0), ST(i). */
	{ 0xD8, 1, 0, -1, 2, "fadd" },
	{ 0xD8, 1, 1, -1, 2, "fmul" },
	{ 0xD8, 1, 4, -1, 2, "fsub" },
	{ 0xD8, 1, 6, -1, 2, "fdiv" },

	/* D9: FLDS (/0), FSTPS (/3), FLDENV (/4), FLDCW (/5), FNSTENV (/6), FNSTCW (/7) with memory; FLD ST(i) (C0 + i) and FCHS (E0). */
	{ 0xD9, 0, 0, -1, 0, "flds" },
	{ 0xD9, 0, 3, -1, 0, "fstps" },
	{ 0xD9, 0, 4, -1, 0, "fldenv" },
	{ 0xD9, 0, 5, -1, 0, "fldcw" },
	{ 0xD9, 0, 6, -1, 0, "fnstenv" },
	{ 0xD9, 0, 7, -1, 0, "fnstcw" },
	{ 0xD9, 1, 0, -1, 1, "fld" },
	{ 0xD9, 1, 4, 0, 0, "fchs" },

	/* DB: FILDL (/0), FISTPL (/3), FLDT (/5), FSTPT (/7) with memory; FNCLEX (E2). */
	{ 0xDB, 0, 0, -1, 0, "fildl" },
	{ 0xDB, 0, 3, -1, 0, "fistpl" },
	{ 0xDB, 0, 5, -1, 0, "fldt" },
	{ 0xDB, 0, 7, -1, 0, "fstpt" },
	{ 0xDB, 1, 4, 2, 0, "fnclex" },

	/* DD: FLDL (/0), FSTPL (/3) with memory; FSTP ST(i) (D8 + i). */
	{ 0xDD, 0, 0, -1, 0, "fldl" },
	{ 0xDD, 0, 3, -1, 0, "fstpl" },
	{ 0xDD, 1, 3, -1, 1, "fstp" },

	/* DF: FILDQ (/5), FISTPQ (/7) with memory; FUCOMIP ST(0), ST(i) (E8 + i). */
	{ 0xDF, 0, 5, -1, 0, "fildq" },
	{ 0xDF, 0, 7, -1, 0, "fistpq" },
	{ 0xDF, 1, 5, -1, 2, "fucomip" }
};

/* Forward declarations. */
static int x64dec_prefixes(struct x64dec_state *state);
static unsigned x64dec_segment(unsigned prefix);
static int x64dec_take(struct x64dec_state *state, unsigned count, uint64_t *value);
static int64_t x64dec_sign_extend(uint64_t value, unsigned count);
static int x64dec_modrm(struct x64dec_state *state);
static int x64dec_find(const struct x64dec_entry *table, size_t count, unsigned opcode, int digit, unsigned prefix, const struct x64dec_entry **found);
static int x64dec_operand_size(const struct x64dec_state *state, const struct x64dec_entry *entry, unsigned *size);
static int x64dec_set_register(const struct x64dec_state *state, struct x64_asm_operand *operand, unsigned size, unsigned number);
static void x64dec_set_xmm(struct x64_asm_operand *operand, unsigned number);
static void x64dec_set_immediate(struct x64_asm_operand *operand, int64_t value);
static void x64dec_set_target(struct x64_asm_operand *operand, int64_t value);
static int x64dec_set_rm(const struct x64dec_state *state, struct x64_asm_operand *operand, unsigned size, int is_xmm);
static int x64dec_set_reg_field(const struct x64dec_state *state, struct x64_asm_operand *operand, unsigned size, int is_xmm);
static int x64dec_read_immediate(struct x64dec_state *state, unsigned count, int is_signed, struct x64_asm_operand *operand);
static void x64dec_name(struct x64dec_inst *out, const struct x64dec_entry *entry, unsigned size, unsigned opcode);
static int x64dec_operands(struct x64dec_state *state, const struct x64dec_entry *entry, unsigned opcode, unsigned size, struct x64dec_inst *out);
static int x64dec_entry_decode(struct x64dec_state *state, const struct x64dec_entry *table, size_t count, unsigned opcode, struct x64dec_inst *out);
static int x64dec_one_byte(struct x64dec_state *state, unsigned opcode, struct x64dec_inst *out);
static int x64dec_two_byte(struct x64dec_state *state, struct x64dec_inst *out);
static int x64dec_x87(struct x64dec_state *state, unsigned escape, struct x64dec_inst *out);

/*
 * Decodes the instruction at bytes: 0, or -1 for an encoding outside the subset or one that runs past length.
 */
int
x64dec_decode(
	const unsigned char *bytes,
	size_t length,
	struct x64dec_inst *out)
{
	struct x64dec_state state;
	uint64_t opcode_byte;
	unsigned opcode;
	int status;

	/* Clears the result and the state, so a refusal leaves nothing half written. */
	memset(out, 0, sizeof(*out));
	memset(&state, 0, sizeof(state));
	state.bytes = bytes;
	state.length = length;

	/* Reads the legacy prefixes and the REX byte. */
	status = x64dec_prefixes(&state);
	if (status != 0)
		return -1;

	/* Reads the first opcode byte. */
	status = x64dec_take(&state, 1, &opcode_byte);
	if (status != 0)
		return -1;
	opcode = (unsigned)opcode_byte;

	/* Chooses the map: 0F starts the two-byte map, D8 to DF are the x87 escapes, the rest are the one-byte map. */
	if (opcode == 0x0F) {
		status = x64dec_two_byte(&state, out);
	} else if (opcode >= 0xD8 && opcode <= 0xDF) {
		status = x64dec_x87(&state, opcode, out);
	} else {
		status = x64dec_one_byte(&state, opcode, out);
	}
	if (status != 0) {
		memset(out, 0, sizeof(*out));
		return -1;
	}

	/* The processor refuses an instruction of more than fifteen bytes. */
	if (state.position > X64DEC_MAX_LENGTH) {
		memset(out, 0, sizeof(*out));
		return -1;
	}

	/* Publishes the length and the lock prefix, which only the instructions that take it get this far with. */
	out->length = (unsigned)state.position;
	out->lock = state.lock;

	/* Succeeded: the instruction is decoded. */
	return 0;
}

/*
 * Reads the legacy prefixes (lock, repeat, the segments, 66 and 67) in any order, then a REX byte.
 *
 * Values referenced: [SDM2] Chapter 2.1.1 "Instruction Prefixes" (the groups: lock and repeat, segment override, operand-size override, address-size override) and 2.2.1 "REX Prefixes" (0100WRXB, immediately before the opcode).  A prefix written twice, F2 with F3, and two segments are refused.
 */
static int
x64dec_prefixes(
	struct x64dec_state *state)
{
	uint64_t byte;
	unsigned prefix;
	unsigned segment;
	int status;
	int more;

	/* Reads prefixes until a byte is not one. */
	more = 1;
	while (more) {
		/* The opcode would run past the bytes. */
		if (state->position >= state->length)
			return -1;
		prefix = state->bytes[state->position];
		segment = x64dec_segment(prefix);

		/* Takes the prefix into the state, or leaves the loop at the opcode or REX byte. */
		if (prefix == 0xF0) {
			if (state->lock)
				return -1;
			state->lock = 1;
		} else if (prefix == 0xF2) {
			if (state->repne)
				return -1;
			state->repne = 1;
		} else if (prefix == 0xF3) {
			if (state->rep)
				return -1;
			state->rep = 1;
		} else if (segment != 0) {
			if (state->segment != 0)
				return -1;
			state->segment = segment;
		} else if (prefix == 0x67) {
			if (state->address_size_prefix)
				return -1;
			state->address_size_prefix = 1;
		} else if (prefix == 0x66) {
			if (state->operand_size_prefix)
				return -1;
			state->operand_size_prefix = 1;
		} else {
			more = 0;
		}
		if (more) {
			status = x64dec_take(state, 1, &byte);
			if (status != 0)
				return -1;
		}
	}

	/* F2 and F3 together are two repeat prefixes: refused. */
	if (state->rep && state->repne)
		return -1;

	/* Reads the REX byte, 0100WRXB, when one is there. */
	prefix = state->bytes[state->position];
	if (prefix >= 0x40 && prefix <= 0x4F) {
		state->rex_present = 1;
		state->rex_w = (prefix >> 3) & 1U;
		state->rex_r = (prefix >> 2) & 1U;
		state->rex_x = (prefix >> 1) & 1U;
		state->rex_b = prefix & 1U;
		status = x64dec_take(state, 1, &byte);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the prefixes are read. */
	return 0;
}

/*
 * Tells which segment a prefix byte names: its X64_SEGMENT_*, or 0 for a byte that is not a segment prefix.
 *
 * Values referenced: [SDM2] Chapter 2.1.1 "Instruction Prefixes", Group 2: 2E CS, 36 SS, 3E DS, 26 ES, 64 FS, 65 GS.
 */
static unsigned
x64dec_segment(
	unsigned prefix)
{
	/* Each segment has a prefix byte of its own. */
	switch (prefix) {
	case 0x26:
		return X64_SEGMENT_ES;

	case 0x2E:
		return X64_SEGMENT_CS;

	case 0x36:
		return X64_SEGMENT_SS;

	case 0x3E:
		return X64_SEGMENT_DS;

	case 0x64:
		return X64_SEGMENT_FS;

	case 0x65:
		return X64_SEGMENT_GS;

	default:
		return 0;
	}
}

/*
 * Takes count bytes (at most 8) little endian from the instruction: 0, or -1 when they run past the bytes.
 */
static int
x64dec_take(
	struct x64dec_state *state,
	unsigned count,
	uint64_t *value)
{
	uint64_t result;
	unsigned index;

	/* Refuses a field that runs past the end of the bytes. */
	if (state->length - state->position < count)
		return -1;

	/* Assembles the little-endian value. */
	result = 0;
	for (index = 0;
	     index < count;
	     index++)
		result |= (uint64_t)state->bytes[state->position + index] << (8 * index);
	state->position += count;
	*value = result;

	/* Succeeded: the field is read. */
	return 0;
}

/*
 * Sign-extends the low count bytes of value to 64 bits.
 */
static int64_t
x64dec_sign_extend(
	uint64_t value,
	unsigned count)
{
	uint64_t sign_bit;
	uint64_t mask;

	/* A full 64-bit field is already the value. */
	if (count >= 8)
		return (int64_t)value;

	/* Clears the bits above the field, then subtracts twice the sign bit when it is set. */
	mask = ((uint64_t)1 << (8 * count)) - 1;
	value &= mask;
	sign_bit = (uint64_t)1 << (8 * count - 1);
	if ((value & sign_bit) != 0)
		return (int64_t)value - (int64_t)(sign_bit << 1);

	/* A non-negative field. */
	return (int64_t)value;
}

/*
 * Reads the ModRM byte, the SIB byte and the displacement, and builds the memory operand when the byte names memory.
 *
 * Values referenced: [SDM2] Chapter 2.1.3 "ModR/M and SIB Bytes", 2.1.5 "Addressing-Mode Encoding of ModR/M and SIB Bytes" Table 2-2 (32-bit addressing forms of the ModR/M byte, as used in 64-bit mode with REX) and Table 2-3 (32-bit addressing forms with the SIB byte), and 2.2.1.2 / 2.2.1.6 (REX.X and REX.B extend index and base; mod 00 with rm 101 is RIP + disp32 in 64-bit mode; a SIB base of 101 with mod 00 means no base).  The SIB index 100 means no index unless REX.X is set.
 */
static int
x64dec_modrm(
	struct x64dec_state *state)
{
	uint64_t byte;
	uint64_t field;
	unsigned scale_bits;
	unsigned index_field;
	unsigned base_field;
	unsigned displacement_size;
	int status;

	/* Reads the ModRM byte and splits it into mod, reg and rm. */
	status = x64dec_take(state, 1, &byte);
	if (status != 0)
		return -1;
	state->mod = (unsigned)(byte >> 6) & 3U;
	state->reg_field = (unsigned)(byte >> 3) & 7U;
	state->rm_field = (unsigned)byte & 7U;

	/* A register direct operand has nothing more to read. */
	if (state->mod == 3)
		return 0;

	/* Starts the memory operand: a scale of one until an index says otherwise. */
	memset(&state->memory, 0, sizeof(state->memory));
	state->memory.kind = X64_OPD_MEM;
	state->memory.scale = 1;
	state->memory.expr.is_constant = 1;
	displacement_size = 0;
	if (state->mod == 1)
		displacement_size = 1;
	if (state->mod == 2)
		displacement_size = 4;

	/* Chooses base and index: from the SIB byte when rm is 100, RIP for mod 00 with rm 101, otherwise the rm register. */
	if (state->rm_field == 4) {
		status = x64dec_take(state, 1, &byte);
		if (status != 0)
			return -1;
		scale_bits = (unsigned)(byte >> 6) & 3U;
		index_field = ((unsigned)(byte >> 3) & 7U) | (state->rex_x << 3);
		base_field = (unsigned)byte & 7U;

		/* The index: 100 without REX.X is no index; otherwise the register index_field (r12 with REX.X). */
		if (index_field != 4) {
			state->memory.index = X64_RAX + index_field;
			state->memory.scale = 1U << scale_bits;
		}

		/* The base: 101 with mod 00 is no base and a 32-bit displacement. */
		if (base_field == 5 && state->mod == 0) {
			displacement_size = 4;
		} else {
			state->memory.base = X64_RAX + (base_field | (state->rex_b << 3));
		}
	} else if (state->rm_field == 5 && state->mod == 0) {
		state->memory.base = X64_RIP;
		displacement_size = 4;
	} else {
		state->memory.base = X64_RAX + (state->rm_field | (state->rex_b << 3));
	}

	/* Reads the displacement, sign-extended from its width. */
	if (displacement_size != 0) {
		status = x64dec_take(state, displacement_size, &field);
		if (status != 0)
			return -1;
		state->memory.expr.value = x64dec_sign_extend(field, displacement_size);
	}

	/* The segment of the prefix belongs to the memory operand. */
	state->memory.segment = state->segment;

	/* The prefix 67 makes the base and the index 32-bit registers; an address without either has no spelling that shows it. */
	if (state->address_size_prefix) {
		if (state->memory.base == CG_REG_NONE && state->memory.index == CG_REG_NONE)
			return -1;
		state->memory.address_size = 4;
	}

	/* Succeeded: the ModRM byte and what follows it are read. */
	return 0;
}

/*
 * Finds the row of a table for an opcode byte, a /digit and a mandatory prefix class: 0 when found, -1 when the table has none.
 */
static int
x64dec_find(
	const struct x64dec_entry *table,
	size_t count,
	unsigned opcode,
	int digit,
	unsigned prefix,
	const struct x64dec_entry **found)
{
	size_t index;

	/* Looks for the first row whose opcode run, digit and prefix class fit. */
	for (index = 0;
	     index < count;
	     index++) {
		if (opcode < table[index].opcode)
			continue;
		if (opcode >= (unsigned)table[index].opcode + table[index].span)
			continue;
		if (table[index].digit != X64DEC_ANY_DIGIT && table[index].digit != digit)
			continue;
		if (table[index].prefix != prefix)
			continue;
		*found = &table[index];
		return 0;
	}

	/* The table has no such instruction. */
	return -1;
}

/*
 * Decides the operand size of a row from the prefixes and REX.W by its size class, refusing a prefix the row does not take.
 *
 * Values referenced: [SDM2] Chapter 2.2.1 REX prefixes: REX.W selects a 64-bit operand size; the prefix 66 selects 16 bits; REX.W overrides 66 (the two together are not a form the assembler writes and are refused).
 */
static int
x64dec_operand_size(
	const struct x64dec_state *state,
	const struct x64dec_entry *entry,
	unsigned *size)
{
	/* The prefix 66 is an operand-size prefix only for the rows that choose between 16 and the wider sizes; a mandatory 66 is consumed by the row. */
	switch (entry->size_class) {
	case X64DEC_Z_NONE:
		if (state->rex_w)
			return -1;
		if (state->operand_size_prefix && entry->prefix != X64DEC_P_66)
			return -1;
		*size = 0;
		break;

	case X64DEC_Z_B:
		if (state->rex_w || state->operand_size_prefix)
			return -1;
		*size = 1;
		break;

	case X64DEC_Z_V:
		if (state->rex_w && state->operand_size_prefix)
			return -1;
		*size = 4;
		if (state->operand_size_prefix)
			*size = 2;
		if (state->rex_w)
			*size = 8;
		break;

	case X64DEC_Z_V32:
		if (state->operand_size_prefix)
			return -1;
		*size = 4;
		if (state->rex_w)
			*size = 8;
		break;

	case X64DEC_Z_Q:
		if (!state->rex_w)
			return -1;
		if (state->operand_size_prefix && entry->prefix != X64DEC_P_66)
			return -1;
		*size = 8;
		break;

	case X64DEC_Z_W64:
		if (state->rex_w || state->operand_size_prefix)
			return -1;
		*size = 8;
		break;

	default:
		return -1;
	}

	/* Succeeded: the operand size is chosen. */
	return 0;
}

/*
 * Makes a general register operand of size bytes: 0, or -1 for a high byte register, which the subset does not write.
 *
 * Values referenced: [SDM2] Chapter 2.2.1.2 "More on REX Prefix Fields" (byte registers 4 to 7 are spl, bpl, sil and dil with any REX prefix, and ah, ch, dh and bh without one).
 */
static int
x64dec_set_register(
	const struct x64dec_state *state,
	struct x64_asm_operand *operand,
	unsigned size,
	unsigned number)
{
	/* Numbers 4 to 7 of a byte register without REX name ah, ch, dh and bh. */
	if (size == 1 && number >= 4 && number <= 7 && !state->rex_present)
		return -1;

	/* Fills the register operand. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = X64_OPD_REG;
	operand->reg = X64_RAX + number;
	operand->size = size;

	/* Succeeded: the register is set. */
	return 0;
}

/*
 * Makes an XMM register operand, whose size 16 marks a vector register.
 */
static void
x64dec_set_xmm(
	struct x64_asm_operand *operand,
	unsigned number)
{
	/* Fills the register operand. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = X64_OPD_REG;
	operand->reg = X64_XMM0 + number;
	operand->size = 16;
}

/*
 * Makes an immediate operand with a constant value.
 */
static void
x64dec_set_immediate(
	struct x64_asm_operand *operand,
	int64_t value)
{
	/* Fills the immediate operand. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = X64_OPD_IMM;
	operand->expr.is_constant = 1;
	operand->expr.value = value;
}

/*
 * Makes a branch target operand: the displacement as written in the bytes.
 */
static void
x64dec_set_target(
	struct x64_asm_operand *operand,
	int64_t value)
{
	/* Fills the target operand. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = X64_OPD_TARGET;
	operand->expr.is_constant = 1;
	operand->expr.value = value;
}

/*
 * Makes the operand of the ModRM rm field: a register of size bytes (an XMM register for is_xmm) when mod is 3, otherwise the memory operand.
 */
static int
x64dec_set_rm(
	const struct x64dec_state *state,
	struct x64_asm_operand *operand,
	unsigned size,
	int is_xmm)
{
	unsigned number;
	int status;

	/* A memory operand is the one built while reading the ModRM byte. */
	if (state->mod != 3) {
		*operand = state->memory;
		return 0;
	}

	/* A register operand: the rm field extended by REX.B. */
	number = state->rm_field | (state->rex_b << 3);
	if (is_xmm) {
		x64dec_set_xmm(operand, number);
		return 0;
	}

	/* A general register of the operation's size. */
	status = x64dec_set_register(state, operand, size, number);
	if (status != 0)
		return -1;

	/* Succeeded: the operand is set. */
	return 0;
}

/*
 * Makes the operand of the ModRM reg field extended by REX.R: a general register of size bytes, or an XMM register for is_xmm.
 */
static int
x64dec_set_reg_field(
	const struct x64dec_state *state,
	struct x64_asm_operand *operand,
	unsigned size,
	int is_xmm)
{
	unsigned number;
	int status;

	/* The reg field extended by REX.R. */
	number = state->reg_field | (state->rex_r << 3);

	/* An XMM register. */
	if (is_xmm) {
		x64dec_set_xmm(operand, number);
		return 0;
	}

	/* A general register of the operation's size. */
	status = x64dec_set_register(state, operand, size, number);
	if (status != 0)
		return -1;

	/* Succeeded: the operand is set. */
	return 0;
}

/*
 * Reads an immediate of count bytes as an operand: sign-extended, or zero-extended for a shift count and the operand of int.
 */
static int
x64dec_read_immediate(
	struct x64dec_state *state,
	unsigned count,
	int is_signed,
	struct x64_asm_operand *operand)
{
	uint64_t field;
	int64_t value;
	int status;

	/* Reads the field. */
	status = x64dec_take(state, count, &field);
	if (status != 0)
		return -1;

	/* Extends it by its sign or by zeros. */
	if (is_signed) {
		value = x64dec_sign_extend(field, count);
	} else {
		value = (int64_t)field;
	}
	x64dec_set_immediate(operand, value);

	/* Succeeded: the immediate is read. */
	return 0;
}

/*
 * Writes the mnemonic of a row: the stem, with the condition, the size suffix, or the movzx and movsx letters as the row says.
 */
static void
x64dec_name(
	struct x64dec_inst *out,
	const struct x64dec_entry *entry,
	unsigned size,
	unsigned opcode)
{
	char letter;
	char source_letter;
	size_t length;

	/* Starts from the stem. */
	strcpy(out->mnemonic, entry->name);
	length = strlen(out->mnemonic);

	/* The letter of the operation size: b, w, l, q. */
	letter = 'l';
	if (size == 1)
		letter = 'b';
	if (size == 2)
		letter = 'w';
	if (size == 8)
		letter = 'q';

	/* A condition from the low four bits of the opcode (j, set and cmov). */
	if ((entry->flags & X64DEC_F_CONDITION) != 0) {
		strcat(out->mnemonic, x64dec_conditions[opcode & 15U]);
		length = strlen(out->mnemonic);
	}

	/* The compare and exchange of a pair of registers is cmpxchg8b, or cmpxchg16b at 64 bits. */
	if ((entry->flags & X64DEC_F_CMPXCHG16B) != 0) {
		if (size == 8)
			strcpy(out->mnemonic, "cmpxchg16b");
		return;
	}

	/* The sign-extension of the accumulator is cltd, or cqto at 64 bits. */
	if ((entry->flags & X64DEC_F_CQTO) != 0) {
		if (size == 8)
			strcpy(out->mnemonic, "cqto");
		return;
	}

	/* The movzx and movsx names carry the source size and then the operation size. */
	if ((entry->flags & X64DEC_F_MOVX_NAME) != 0) {
		source_letter = 'b';
		if (entry->source_size == 2)
			source_letter = 'w';
		out->mnemonic[length] = source_letter;
		out->mnemonic[length + 1] = letter;
		out->mnemonic[length + 2] = '\0';
		return;
	}

	/* The size suffix. */
	if ((entry->flags & X64DEC_F_SUFFIX) != 0) {
		out->mnemonic[length] = letter;
		out->mnemonic[length + 1] = '\0';
	}
}

/*
 * Reads the operands of a row in the order its shape says, filling out.
 *
 * Values referenced: [SDM2] the operand-encoding tables of the instruction pages (ModRM:reg, ModRM:r/m, imm8, and so on) and Chapter 2 for the immediates: Iz is 16 bits with the prefix 66 and otherwise 32 bits, sign-extended for a 64-bit operation (there is no 64-bit immediate except in B8 + r with REX.W).
 */
static int
x64dec_operands(
	struct x64dec_state *state,
	const struct x64dec_entry *entry,
	unsigned opcode,
	unsigned size,
	struct x64dec_inst *out)
{
	unsigned immediate_size;
	unsigned number;
	int status;

	/* The size of an immediate of the operation: 8 or 16 bits for those sizes, 32 bits for 32 and 64. */
	immediate_size = 4;
	if (size == 1)
		immediate_size = 1;
	if (size == 2)
		immediate_size = 2;

	/* Reads the operands by shape. */
	switch (entry->shape) {
	case X64DEC_S_NONE:
		out->operand_count = 0;
		break;

	case X64DEC_S_MR:
		status = x64dec_set_reg_field(state, &out->op[0], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_set_rm(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_RM:
		status = x64dec_set_rm(state, &out->op[0], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_set_reg_field(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_MI:
		status = x64dec_set_rm(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_read_immediate(state, immediate_size, 1, &out->op[0]);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_MI8:
		status = x64dec_set_rm(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_read_immediate(state, 1, 1, &out->op[0]);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_ACC_I:
		status = x64dec_read_immediate(state, immediate_size, 1, &out->op[0]);
		if (status != 0)
			return -1;
		status = x64dec_set_register(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_E:
		status = x64dec_set_rm(state, &out->op[0], size, 0);
		if (status != 0)
			return -1;
		out->operand_count = 1;
		break;

	case X64DEC_S_E_INDIRECT:
		status = x64dec_set_rm(state, &out->op[0], size, 0);
		if (status != 0)
			return -1;
		out->op[0].indirect = 1;
		out->operand_count = 1;
		break;

	case X64DEC_S_E_I8U:
		status = x64dec_set_rm(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_read_immediate(state, 1, 0, &out->op[0]);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_E_ONE:
		status = x64dec_set_rm(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		x64dec_set_immediate(&out->op[0], 1);
		out->operand_count = 2;
		break;

	case X64DEC_S_E_CL:
		status = x64dec_set_rm(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_set_register(state, &out->op[0], 1, 1);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_MR_I8U:
		status = x64dec_set_reg_field(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_set_rm(state, &out->op[2], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_read_immediate(state, 1, 0, &out->op[0]);
		if (status != 0)
			return -1;
		out->operand_count = 3;
		break;

	case X64DEC_S_MR_CL:
		status = x64dec_set_register(state, &out->op[0], 1, 1);
		if (status != 0)
			return -1;
		status = x64dec_set_reg_field(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_set_rm(state, &out->op[2], size, 0);
		if (status != 0)
			return -1;
		out->operand_count = 3;
		break;

	case X64DEC_S_PLUS_R:
		number = (opcode & 7U) | (state->rex_b << 3);
		status = x64dec_set_register(state, &out->op[0], size, number);
		if (status != 0)
			return -1;
		out->operand_count = 1;
		break;

	case X64DEC_S_PLUS_R_ACC:
		number = (opcode & 7U) | (state->rex_b << 3);
		status = x64dec_set_register(state, &out->op[0], size, number);
		if (status != 0)
			return -1;
		status = x64dec_set_register(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_MOV_B_IMM:
		number = (opcode & 7U) | (state->rex_b << 3);
		status = x64dec_set_register(state, &out->op[1], 1, number);
		if (status != 0)
			return -1;
		status = x64dec_read_immediate(state, 1, 1, &out->op[0]);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_MOV_V_IMM:
		number = (opcode & 7U) | (state->rex_b << 3);
		status = x64dec_set_register(state, &out->op[1], size, number);
		if (status != 0)
			return -1;

		/* B8 + r with REX.W carries a full 64-bit immediate and is spelled movabsq. */
		if (size == 8) {
			status = x64dec_read_immediate(state, 8, 1, &out->op[0]);
			strcpy(out->mnemonic, "movabsq");
		} else {
			status = x64dec_read_immediate(state, immediate_size, 1, &out->op[0]);
		}
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_IMUL3:
		status = x64dec_set_rm(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_set_reg_field(state, &out->op[2], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_read_immediate(state, immediate_size, 1, &out->op[0]);
		if (status != 0)
			return -1;
		out->operand_count = 3;
		break;

	case X64DEC_S_IMUL3_I8:
		status = x64dec_set_rm(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_set_reg_field(state, &out->op[2], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_read_immediate(state, 1, 1, &out->op[0]);
		if (status != 0)
			return -1;
		out->operand_count = 3;
		break;

	case X64DEC_S_REL8:
		status = x64dec_read_immediate(state, 1, 1, &out->op[0]);
		if (status != 0)
			return -1;
		x64dec_set_target(&out->op[0], out->op[0].expr.value);
		out->operand_count = 1;
		break;

	case X64DEC_S_REL32:
		status = x64dec_read_immediate(state, 4, 1, &out->op[0]);
		if (status != 0)
			return -1;
		x64dec_set_target(&out->op[0], out->op[0].expr.value);
		out->operand_count = 1;
		break;

	case X64DEC_S_INT:
		status = x64dec_read_immediate(state, 1, 0, &out->op[0]);
		if (status != 0)
			return -1;
		out->operand_count = 1;
		break;

	case X64DEC_S_SETCC:
		status = x64dec_set_rm(state, &out->op[0], 1, 0);
		if (status != 0)
			return -1;
		out->operand_count = 1;
		break;

	case X64DEC_S_X_XM:
		status = x64dec_set_rm(state, &out->op[0], 16, 1);
		if (status != 0)
			return -1;
		status = x64dec_set_reg_field(state, &out->op[1], 16, 1);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_XM_X:
		status = x64dec_set_reg_field(state, &out->op[0], 16, 1);
		if (status != 0)
			return -1;
		status = x64dec_set_rm(state, &out->op[1], 16, 1);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_I2F:
		status = x64dec_set_rm(state, &out->op[0], size, 0);
		if (status != 0)
			return -1;
		status = x64dec_set_reg_field(state, &out->op[1], 16, 1);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_F2I:
		status = x64dec_set_rm(state, &out->op[0], 16, 1);
		if (status != 0)
			return -1;
		status = x64dec_set_reg_field(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_MOVQ_TO_X:
		status = x64dec_set_rm(state, &out->op[0], 8, 0);
		if (status != 0)
			return -1;
		status = x64dec_set_reg_field(state, &out->op[1], 16, 1);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_MOVQ_FROM_X:
		status = x64dec_set_reg_field(state, &out->op[0], 16, 1);
		if (status != 0)
			return -1;
		status = x64dec_set_rm(state, &out->op[1], 8, 0);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	case X64DEC_S_MOVX:
		status = x64dec_set_rm(state, &out->op[0], entry->source_size, 0);
		if (status != 0)
			return -1;
		status = x64dec_set_reg_field(state, &out->op[1], size, 0);
		if (status != 0)
			return -1;
		out->operand_count = 2;
		break;

	default:
		return -1;
	}

	/* Succeeded: the operands are read. */
	return 0;
}

/*
 * Decodes one instruction of a table: finds the row by opcode, /digit and prefixes, checks the prefixes, reads the ModRM byte when the row takes operands from it, and the operands.
 */
static int
x64dec_entry_decode(
	struct x64dec_state *state,
	const struct x64dec_entry *table,
	size_t count,
	unsigned opcode,
	struct x64dec_inst *out)
{
	const struct x64dec_entry *entry;
	unsigned size;
	int digit;
	int found;
	int status;
	int is_register;
	int wants_modrm;

	/* The digit the ModRM byte would select, peeked without reading; -2 when the bytes end here, which no group row matches. */
	digit = -2;
	if (state->position < state->length)
		digit = (state->bytes[state->position] >> 3) & 7;

	/* Finds the row.  F3 and F2 are only ever mandatory prefixes; 66 is tried as a mandatory prefix first, and as an operand-size prefix after. */
	entry = NULL;
	found = -1;
	if (state->rep) {
		if (state->operand_size_prefix)
			return -1;
		found = x64dec_find(table, count, opcode, digit, X64DEC_P_F3, &entry);
	} else if (state->repne) {
		if (state->operand_size_prefix)
			return -1;
		found = x64dec_find(table, count, opcode, digit, X64DEC_P_F2, &entry);
	} else {
		if (state->operand_size_prefix)
			found = x64dec_find(table, count, opcode, digit, X64DEC_P_66, &entry);
		if (found != 0)
			found = x64dec_find(table, count, opcode, digit, X64DEC_P_NONE, &entry);
	}
	if (found != 0)
		return -1;

	/* A group row takes its digit from the reg field, which REX.R would extend into another opcode. */
	if (entry->digit != X64DEC_ANY_DIGIT && state->rex_r)
		return -1;

	/* Decides the operand size, refusing a prefix the row does not take. */
	status = x64dec_operand_size(state, entry, &size);
	if (status != 0)
		return -1;

	/* The shapes below take their operands from the opcode and the bytes after it, without a ModRM byte. */
	wants_modrm = 1;
	switch (entry->shape) {
	case X64DEC_S_NONE:
	case X64DEC_S_ACC_I:
	case X64DEC_S_PLUS_R:
	case X64DEC_S_PLUS_R_ACC:
	case X64DEC_S_MOV_B_IMM:
	case X64DEC_S_MOV_V_IMM:
	case X64DEC_S_REL8:
	case X64DEC_S_REL32:
	case X64DEC_S_INT:
		wants_modrm = 0;
		break;

	default:
		break;
	}

	/* Reads the ModRM byte, the SIB byte and the displacement. */
	if (wants_modrm) {
		status = x64dec_modrm(state);
		if (status != 0)
			return -1;

		/* A memory-only row (lea, cmpxchg8b) refuses a register in the rm field. */
		if ((entry->flags & X64DEC_F_MEM_ONLY) != 0 && state->mod == 3)
			return -1;
	}

	/* The segment and address-size prefixes need a memory operand to apply to. */
	is_register = 0;
	if (!wants_modrm || state->mod == 3)
		is_register = 1;
	if (is_register && state->segment != 0)
		return -1;
	if (is_register && state->address_size_prefix)
		return -1;

	/* The lock prefix needs a row that takes it and a memory destination. */
	if (state->lock) {
		if ((entry->flags & X64DEC_F_LOCK) == 0)
			return -1;
		if (!wants_modrm || state->mod == 3)
			return -1;
	}

	/* A repeat prefix that is written before the instruction is reported beside the mnemonic. */
	if ((entry->flags & X64DEC_F_REP) != 0)
		out->rep = 0xF3;

	/* Writes the mnemonic, then reads the operands. */
	x64dec_name(out, entry, size, opcode);
	status = x64dec_operands(state, entry, opcode, size, out);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is decoded. */
	return 0;
}

/*
 * Decodes an instruction of the one-byte map: a group opcode (whose /digit selects the instruction) goes to the group rows, the others to the plain rows.
 */
static int
x64dec_one_byte(
	struct x64dec_state *state,
	unsigned opcode,
	struct x64dec_inst *out)
{
	size_t index;
	int status;
	int is_group;

	/* 90 with REX.B is XCHG with r8, not a NOP. */
	if (opcode == 0x90 && state->rex_b) {
		status = x64dec_entry_decode(state, &x64dec_exchange_r8, 1, opcode, out);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Tells a group opcode from a plain one by looking for it in the group rows. */
	is_group = 0;
	for (index = 0;
	     index < ZC_COUNTOF(x64dec_group_map);
	     index++) {
		if (x64dec_group_map[index].opcode == opcode)
			is_group = 1;
	}

	/* Decodes by the rows of the kind. */
	if (is_group) {
		status = x64dec_entry_decode(state, x64dec_group_map, ZC_COUNTOF(x64dec_group_map), opcode, out);
	} else {
		status = x64dec_entry_decode(state, x64dec_one_byte_map, ZC_COUNTOF(x64dec_one_byte_map), opcode, out);
	}
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is decoded. */
	return 0;
}

/*
 * Decodes an instruction of the two-byte map (the opcode byte after 0F), with MFENCE as its one special case.
 */
static int
x64dec_two_byte(
	struct x64dec_state *state,
	struct x64dec_inst *out)
{
	uint64_t byte;
	unsigned opcode;
	int status;

	/* Reads the second opcode byte. */
	status = x64dec_take(state, 1, &byte);
	if (status != 0)
		return -1;
	opcode = (unsigned)byte;

	/* MFENCE is Group 15 with the ModRM byte F0 exactly (mod 11, /6, rm 0), with no prefix; the other members of the group are outside the subset. */
	if (opcode == 0xAE) {
		if (state->lock ||
		    state->segment != 0 ||
		    state->address_size_prefix ||
		    state->operand_size_prefix ||
		    state->rep ||
		    state->repne ||
		    state->rex_w)
			return -1;
		status = x64dec_take(state, 1, &byte);
		if (status != 0)
			return -1;
		if (byte != 0xF0)
			return -1;
		strcpy(out->mnemonic, "mfence");
		return 0;
	}

	/* The other two-byte instructions are rows of the table. */
	status = x64dec_entry_decode(state, x64dec_two_byte_map, ZC_COUNTOF(x64dec_two_byte_map), opcode, out);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is decoded. */
	return 0;
}

/*
 * Decodes an x87 instruction of the escapes D8 to DF: a memory form selected by the nnn field, or a register form selected by the whole ModRM byte or the nnn field with a stack register in the low bits.
 *
 * Values referenced: [SDM2] Appendix A, A.5 Tables A-7 to A-22; Chapter 2.1.3 for the ModRM byte.  The x87 instructions take no REX.W, no repeat prefix and no operand-size prefix in the subset.
 */
static int
x64dec_x87(
	struct x64dec_state *state,
	unsigned escape,
	struct x64dec_inst *out)
{
	const struct x64dec_x87_entry *entry;
	size_t index;
	int is_register;
	int status;

	/* The x87 forms take none of these prefixes. */
	if (state->lock || state->operand_size_prefix || state->rep || state->repne || state->rex_w)
		return -1;

	/* Reads the ModRM byte (a memory form also reads its SIB byte and displacement). */
	status = x64dec_modrm(state);
	if (status != 0)
		return -1;
	is_register = (state->mod == 3);

	/* Finds the row by escape byte, memory or register form, nnn field and, for a fixed one, the low bits. */
	entry = NULL;
	for (index = 0;
	     index < ZC_COUNTOF(x64dec_x87_map);
	     index++) {
		if (x64dec_x87_map[index].escape != escape)
			continue;
		if (x64dec_x87_map[index].is_register != (unsigned)is_register)
			continue;
		if (x64dec_x87_map[index].digit != state->reg_field)
			continue;
		if (x64dec_x87_map[index].low >= 0 && (unsigned)x64dec_x87_map[index].low != state->rm_field)
			continue;
		entry = &x64dec_x87_map[index];
		break;
	}
	if (entry == NULL)
		return -1;

	/* The segment and address-size prefixes apply to a memory form only. */
	if (is_register && state->segment != 0)
		return -1;
	if (is_register && state->address_size_prefix)
		return -1;

	/* A memory form has the memory operand. */
	strcpy(out->mnemonic, entry->name);
	out->operand_count = 0;
	if (!is_register) {
		out->op[0] = state->memory;
		out->operand_count = 1;
		return 0;
	}

	/* A register form has the stack register st(i) of the low bits and, for two operands, st(0). */
	if (entry->count >= 1) {
		memset(&out->op[0], 0, sizeof(out->op[0]));
		out->op[0].kind = X64_OPD_REG;
		out->op[0].st_index = state->rm_field;
		out->op[0].size = 10;
		out->operand_count = 1;
	}
	if (entry->count == 2) {
		memset(&out->op[1], 0, sizeof(out->op[1]));
		out->op[1].kind = X64_OPD_REG;
		out->op[1].size = 10;
		out->operand_count = 2;
	}

	/* Succeeded: the x87 instruction is decoded. */
	return 0;
}
