/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The independent i386 decoder of the tests, written from the instruction
 * set reference without reading the encoder.
 *
 * The decoder follows the opcode maps of the manual: the prefixes are read
 * first, then the opcode byte (one byte, 0F and a second byte, or an x87
 * escape D8 to DF) selects a row of a table, and for a group opcode the
 * /digit of the ModRM byte does too.  The tables are keyed by the opcode
 * byte, where the encoder's table is keyed by mnemonic, so that a slip
 * copied between the two is unlikely.
 *
 * An instruction is decoded to one canonical AT&T text: the mnemonic with
 * its size suffix, the operands source first, a memory operand as
 * disp(base,index,scale), a branch target as .+N or .-N from the start of
 * the instruction.  The encodings a compiler does not write are read too
 * when they mean the same as an encodable form (the one-byte inc and dec,
 * the accumulator forms, a shift by one, the 8-bit jumps, test with the
 * accumulator).
 *
 * What is refused: an instruction outside the subset the assembler knows
 * (string instructions, far transfers, segment register moves, SSE and MMX,
 * the system instructions), a prefix the instruction does not take (the
 * address-size prefix, the repeat prefixes, a segment other than gs, an
 * operand-size prefix where the size is fixed, lock without a memory
 * destination that takes it, a segment prefix without memory, a prefix
 * written twice), a ModRM field the instruction fixes (the reg field of
 * setcc), more than 15 bytes, and a byte string that ends inside an
 * instruction.
 */

#include <stddef.h>
#include <string.h>

#include "tests/i386dec.h"

/* The /digit field of an entry that takes any digit (an entry outside the groups). */
#define I386DEC_ANY_DIGIT	(-1)

/* The longest instruction, in bytes, the processor accepts. */
#define I386DEC_MAX_LENGTH	15

/* The size of the buffer of one operand's text, which holds the longest memory operand with its segment. */
#define I386DEC_OPERAND_SIZE	64

/* The most operands of one instruction. */
#define I386DEC_OPERAND_MAX	3

/* The size of the buffer of the mnemonic, with the condition and the size suffix. */
#define I386DEC_NAME_SIZE	32

/*
 * How the operand size of an entry is chosen: by the prefix 66, or fixed.
 */
enum i386dec_size_class {
	I386DEC_Z_B,		/* 8 bits: no 66 */
	I386DEC_Z_V,		/* 16 bits with 66, otherwise 32 */
	I386DEC_Z_32		/* 32 bits, or no operand size at all: no 66 */
};

/*
 * How the operands of an entry are read: which fields of the instruction, and in what order.
 */
enum i386dec_shape {
	I386DEC_S_NONE,		/* no operand */
	I386DEC_S_MR,		/* reg, r/m */
	I386DEC_S_RM,		/* r/m, reg */
	I386DEC_S_MI,		/* imm (8 bits for a byte, otherwise the operand size), r/m */
	I386DEC_S_MI8S,		/* imm8 sign-extended, r/m */
	I386DEC_S_ACC_I,	/* imm, the accumulator */
	I386DEC_S_E,		/* r/m */
	I386DEC_S_E_INDIRECT,	/* *r/m (call and jmp) */
	I386DEC_S_E_I8U,	/* imm8 unsigned, r/m (a shift count) */
	I386DEC_S_E_ONE,	/* $1, r/m (a shift by one) */
	I386DEC_S_E_CL,		/* %cl, r/m */
	I386DEC_S_PLUS_R,	/* the register in the low bits of the opcode */
	I386DEC_S_XCHG_ACC,	/* the register in the low bits of the opcode, the accumulator (91 to 97) */
	I386DEC_S_MOFFS_LOAD,	/* moffs, the accumulator (A0, A1) */
	I386DEC_S_MOFFS_STORE,	/* the accumulator, moffs (A2, A3) */
	I386DEC_S_INT3,		/* $3: the one-byte breakpoint */
	I386DEC_S_MOV_B_IMM,	/* imm8, the register in the low bits of the opcode (B0 to B7) */
	I386DEC_S_MOV_V_IMM,	/* imm (the operand size), the register in the low bits (B8 to BF) */
	I386DEC_S_IMUL3,	/* imm (the operand size), r/m, reg */
	I386DEC_S_IMUL3_I8,	/* imm8 sign-extended, r/m, reg */
	I386DEC_S_REL8,		/* rel8 */
	I386DEC_S_REL32,	/* rel32 */
	I386DEC_S_INT,		/* imm8 unsigned */
	I386DEC_S_RET_I,	/* imm16 unsigned */
	I386DEC_S_PUSH_I32,	/* imm32 */
	I386DEC_S_PUSH_I8,	/* imm8 sign-extended */
	I386DEC_S_SETCC,	/* r/m8, the reg field being zero */
	I386DEC_S_MOVX,		/* r/m of the source size, reg of the operation size (movzx, movsx) */
	I386DEC_S_SHD_I		/* imm8 unsigned, reg, r/m (shld, shrd) */
};

/* The suffix of the size of the operation is appended to the name. */
#define I386DEC_F_SUFFIX	0x01U

/* The lock prefix is accepted, with a memory operand that is the destination. */
#define I386DEC_F_LOCK		0x02U

/* The ModRM byte must name memory (lea, cmpxchg8b). */
#define I386DEC_F_MEM_ONLY	0x04U

/* The condition name of the low bits of the opcode is appended to the name (jcc, setcc, cmovcc). */
#define I386DEC_F_CONDITION	0x08U

/* The name is the stem, the letter of the source size, then the letter of the operation size (movzbl). */
#define I386DEC_F_MOVX_NAME	0x10U

/* A segment prefix is refused (lea does not address memory). */
#define I386DEC_F_NO_SEGMENT	0x20U

/*
 * One row of the opcode map: how one opcode byte (a run of them when the low bits are an operand), with its /digit, is read.
 */
struct i386dec_entry {
	unsigned char opcode;		/* the opcode byte, or the first of a run */
	unsigned char span;		/* how many consecutive opcode bytes share the row */
	signed char digit;		/* the /digit of the ModRM reg field, or I386DEC_ANY_DIGIT */
	unsigned char size_class;	/* enum i386dec_size_class */
	unsigned char shape;		/* enum i386dec_shape */
	unsigned char flags;		/* I386DEC_F_* */
	unsigned char source_size;	/* bytes of the r/m operand for I386DEC_S_MOVX */
	const char *name;
};

/*
 * The kind of operand an x87 register form takes.
 */
enum i386dec_x87_shape {
	I386DEC_X_NONE,		/* no operand */
	I386DEC_X_ST_I,		/* %st(i) */
	I386DEC_X_STI_ST,	/* %st(i), %st */
	I386DEC_X_ST_STI,	/* %st, %st(i) */
	I386DEC_X_AX		/* %ax */
};

/*
 * One row of the x87 memory forms: an instruction of an escape byte with the ModRM byte naming memory (the nnn field selects it).
 */
struct i386dec_x87_memory {
	unsigned char escape;		/* D8 to DF */
	unsigned char digit;		/* the nnn field */
	const char *name;
};

/*
 * One row of the x87 register forms: a run of ModRM bytes (C0 and above) of an escape byte, the low three bits being the stack register when the run is longer than one.
 */
struct i386dec_x87_register {
	unsigned char escape;		/* D8 to DF */
	unsigned char modrm;		/* the first ModRM byte of the run */
	unsigned char span;		/* how many consecutive ModRM bytes share the row */
	unsigned char shape;		/* enum i386dec_x87_shape */
	const char *name;
};

/*
 * The state of one decode: the bytes, the position, the prefixes, the ModRM byte and the text being built.
 */
struct i386dec_state {
	const unsigned char *bytes;
	size_t length;
	size_t position;
	int lock;			/* a prefix F0 was read */
	int lock_taken;			/* the instruction takes the lock prefix: it is written in the text */
	int segment;			/* a prefix 65 (gs) was read */
	int memory_used;		/* the instruction has a memory operand, which the segment prefix applies to */
	int size_prefix;		/* a prefix 66 was read */
	int overflow;			/* an operand or the name did not fit its buffer */
	unsigned mod;
	unsigned reg_field;
	unsigned rm_field;
	char memory[I386DEC_OPERAND_SIZE];	/* the text of the memory operand, valid when mod is not 3 */
	char name[I386DEC_NAME_SIZE];
	unsigned operand_count;
	char operand[I386DEC_OPERAND_MAX][I386DEC_OPERAND_SIZE];
};

/*
 * The names of the sixteen conditions of jcc, setcc and cmovcc, indexed by the low four bits of the opcode.
 *
 * Values referenced: [SDM2] Appendix B "Instruction Formats and Encodings", Table B-10 "Encodings of Conditional Test (tttn) Field": O, NO, B, NB, E, NE, BE, NBE, S, NS, P, NP, L, NL, LE, NLE.
 */
static const char *const i386dec_conditions[16] = {
	"o", "no", "b", "ae", "e", "ne", "be", "a",
	"s", "ns", "p", "np", "l", "ge", "le", "g"
};

/*
 * The names of the eight ALU operations in the order of the opcode bits 5 to 3 of 00 to 3F and of the /digit of the immediate groups 80, 81 and 83.
 *
 * Values referenced: [SDM2] Appendix A "Opcode Map", A.3 Table A-2 "One-byte Opcode Map: (00H - F7H)" (rows 0 to 3: ADD, OR, ADC, SBB, AND, SUB, XOR, CMP) and Table A-6 "Opcode Extensions for One- and Two-byte Opcodes by Group Number", Group 1.
 */
static const char *const i386dec_alu_names[8] = {
	"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"
};

/*
 * The names of the registers of the three sizes, indexed by the register number of the ModRM and opcode fields.
 *
 * Values referenced: [SDM2] Chapter 2.1.5 Table 2-2 "32-Bit Addressing Forms with the ModR/M Byte" (the register columns: AL CL DL BL AH CH DH BH, AX CX DX BX SP BP SI DI, EAX ECX EDX EBX ESP EBP ESI EDI for the register numbers 0 to 7).
 */
static const char *const i386dec_names32[8] = {
	"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"
};
static const char *const i386dec_names16[8] = {
	"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"
};
static const char *const i386dec_names8[8] = {
	"al", "cl", "dl", "bl", "ah", "ch", "dh", "bh"
};

/*
 * The six operand forms of the ALU rows 00 to 3F, indexed by the low three bits of the opcode.
 *
 * Values referenced: [SDM2] Appendix A "Opcode Map", A.3 Table A-2, rows 0 to 3 (columns 0 to 5: Eb,Gb; Ev,Gv; Gb,Eb; Gv,Ev; AL,Ib; eAX,Iz); columns 6 and 7 are segment pushes, pops and prefixes and decimal adjusts, which the subset does not contain.
 */
static const struct i386dec_entry i386dec_alu_forms[6] = {
	{ 0x00, 1, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_MR, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, NULL },
	{ 0x01, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MR, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, NULL },
	{ 0x02, 1, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_RM, I386DEC_F_SUFFIX, 0, NULL },
	{ 0x03, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_RM, I386DEC_F_SUFFIX, 0, NULL },
	{ 0x04, 1, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_ACC_I, I386DEC_F_SUFFIX, 0, NULL },
	{ 0x05, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_ACC_I, I386DEC_F_SUFFIX, 0, NULL }
};

/*
 * The three immediate groups 80, 81 and 83, indexed by 0, 1, 2 for the opcodes 80, 81, 83.
 *
 * Values referenced: [SDM2] Appendix A, Table A-6 Group 1 (80: Eb,Ib; 81: Ev,Iz; 83: Ev,Ib sign-extended); 82 is the same as 80 in 16 and 32-bit modes but is not in the subset.
 */
static const struct i386dec_entry i386dec_group1_forms[3] = {
	{ 0x80, 1, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_MI, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, NULL },
	{ 0x81, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MI, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, NULL },
	{ 0x83, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MI8S, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, NULL }
};

/*
 * The instructions of the one-byte opcode map other than the ALU rows and Group 1, with and without a /digit.
 *
 * Values referenced: [SDM2] Appendix A "Opcode Map", A.3 Table A-2 "One-byte Opcode Map: (00H - F7H)" and Table A-3 "One-byte Opcode Map: (08H - FFH)", the addressing and operand codes of A.2 (Eb, Ev, Gb, Gv, Ib, Iz, Jb, Jz, M), and Table A-6 for the groups (Group 2: C0, C1, D0 to D3; Group 3: F6, F7; Group 4: FE; Group 5: FF; Group 11: C6, C7; Group 1A: 8F); the immediate sizes and the fixed 32-bit operand of push, pop, call and jmp from the pages of the instructions.
 */
static const struct i386dec_entry i386dec_one_byte_map[] = {
	/* INC and DEC of a register (40 to 4F): the one-byte forms. */
	{ 0x40, 8, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_PLUS_R, I386DEC_F_SUFFIX, 0, "inc" },
	{ 0x48, 8, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_PLUS_R, I386DEC_F_SUFFIX, 0, "dec" },

	/* PUSH and POP of a register (50 to 5F). */
	{ 0x50, 8, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_PLUS_R, I386DEC_F_SUFFIX, 0, "push" },
	{ 0x58, 8, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_PLUS_R, I386DEC_F_SUFFIX, 0, "pop" },

	/* PUSH Iz (68), IMUL Gv,Ev,Iz (69), PUSH Ib (6A), IMUL Gv,Ev,Ib (6B). */
	{ 0x68, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_PUSH_I32, I386DEC_F_SUFFIX, 0, "push" },
	{ 0x69, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_IMUL3, I386DEC_F_SUFFIX, 0, "imul" },
	{ 0x6A, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_PUSH_I8, I386DEC_F_SUFFIX, 0, "push" },
	{ 0x6B, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_IMUL3_I8, I386DEC_F_SUFFIX, 0, "imul" },

	/* Jcc Jb (70 to 7F). */
	{ 0x70, 16, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_REL8, I386DEC_F_CONDITION, 0, "j" },

	/* TEST Eb,Gb and Ev,Gv (84, 85), XCHG Eb,Gb and Ev,Gv (86, 87); XCHG with memory is locked by the processor, the prefix is accepted. */
	{ 0x84, 1, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_MR, I386DEC_F_SUFFIX, 0, "test" },
	{ 0x85, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MR, I386DEC_F_SUFFIX, 0, "test" },
	{ 0x86, 1, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_MR, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "xchg" },
	{ 0x87, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MR, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "xchg" },

	/* MOV Eb,Gb; Ev,Gv; Gb,Eb; Gv,Ev (88 to 8B). */
	{ 0x88, 1, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_MR, I386DEC_F_SUFFIX, 0, "mov" },
	{ 0x89, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MR, I386DEC_F_SUFFIX, 0, "mov" },
	{ 0x8A, 1, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_RM, I386DEC_F_SUFFIX, 0, "mov" },
	{ 0x8B, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_RM, I386DEC_F_SUFFIX, 0, "mov" },

	/* LEA Gv,M (8D) and POP Ev (8F /0, Group 1A). */
	{ 0x8D, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_RM, I386DEC_F_SUFFIX | I386DEC_F_MEM_ONLY | I386DEC_F_NO_SEGMENT, 0, "lea" },
	{ 0x8F, 1, 0, I386DEC_Z_32, I386DEC_S_E, I386DEC_F_SUFFIX, 0, "pop" },

	/* NOP (90), XCHG eAX with a register (91 to 97), CWD/CDQ (99), SAHF (9E). */
	{ 0x90, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_NONE, 0, 0, "nop" },
	{ 0x91, 7, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_XCHG_ACC, I386DEC_F_SUFFIX, 0, "xchg" },
	{ 0x99, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_NONE, 0, 0, "cltd" },
	{ 0x9E, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_NONE, 0, 0, "sahf" },

	/* MOV between the accumulator and an absolute address, with the 32-bit address of the instruction (A0 to A3). */
	{ 0xA0, 1, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_MOFFS_LOAD, I386DEC_F_SUFFIX, 0, "mov" },
	{ 0xA1, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MOFFS_LOAD, I386DEC_F_SUFFIX, 0, "mov" },
	{ 0xA2, 1, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_MOFFS_STORE, I386DEC_F_SUFFIX, 0, "mov" },
	{ 0xA3, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MOFFS_STORE, I386DEC_F_SUFFIX, 0, "mov" },

	/* TEST AL,Ib and eAX,Iz (A8, A9). */
	{ 0xA8, 1, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_ACC_I, I386DEC_F_SUFFIX, 0, "test" },
	{ 0xA9, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_ACC_I, I386DEC_F_SUFFIX, 0, "test" },

	/* MOV register,Ib (B0 to B7) and MOV register,Iv (B8 to BF). */
	{ 0xB0, 8, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_MOV_B_IMM, I386DEC_F_SUFFIX, 0, "mov" },
	{ 0xB8, 8, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MOV_V_IMM, I386DEC_F_SUFFIX, 0, "mov" },

	/* Group 2 shifts: SHL /4, SHR /5, SAR /7 by an immediate (C0, C1), by one (D0, D1) and by CL (D2, D3). */
	{ 0xC0, 1, 4, I386DEC_Z_B, I386DEC_S_E_I8U, I386DEC_F_SUFFIX, 0, "shl" },
	{ 0xC0, 1, 5, I386DEC_Z_B, I386DEC_S_E_I8U, I386DEC_F_SUFFIX, 0, "shr" },
	{ 0xC0, 1, 7, I386DEC_Z_B, I386DEC_S_E_I8U, I386DEC_F_SUFFIX, 0, "sar" },
	{ 0xC1, 1, 4, I386DEC_Z_V, I386DEC_S_E_I8U, I386DEC_F_SUFFIX, 0, "shl" },
	{ 0xC1, 1, 5, I386DEC_Z_V, I386DEC_S_E_I8U, I386DEC_F_SUFFIX, 0, "shr" },
	{ 0xC1, 1, 7, I386DEC_Z_V, I386DEC_S_E_I8U, I386DEC_F_SUFFIX, 0, "sar" },
	{ 0xD0, 1, 4, I386DEC_Z_B, I386DEC_S_E_ONE, I386DEC_F_SUFFIX, 0, "shl" },
	{ 0xD0, 1, 5, I386DEC_Z_B, I386DEC_S_E_ONE, I386DEC_F_SUFFIX, 0, "shr" },
	{ 0xD0, 1, 7, I386DEC_Z_B, I386DEC_S_E_ONE, I386DEC_F_SUFFIX, 0, "sar" },
	{ 0xD1, 1, 4, I386DEC_Z_V, I386DEC_S_E_ONE, I386DEC_F_SUFFIX, 0, "shl" },
	{ 0xD1, 1, 5, I386DEC_Z_V, I386DEC_S_E_ONE, I386DEC_F_SUFFIX, 0, "shr" },
	{ 0xD1, 1, 7, I386DEC_Z_V, I386DEC_S_E_ONE, I386DEC_F_SUFFIX, 0, "sar" },
	{ 0xD2, 1, 4, I386DEC_Z_B, I386DEC_S_E_CL, I386DEC_F_SUFFIX, 0, "shl" },
	{ 0xD2, 1, 5, I386DEC_Z_B, I386DEC_S_E_CL, I386DEC_F_SUFFIX, 0, "shr" },
	{ 0xD2, 1, 7, I386DEC_Z_B, I386DEC_S_E_CL, I386DEC_F_SUFFIX, 0, "sar" },
	{ 0xD3, 1, 4, I386DEC_Z_V, I386DEC_S_E_CL, I386DEC_F_SUFFIX, 0, "shl" },
	{ 0xD3, 1, 5, I386DEC_Z_V, I386DEC_S_E_CL, I386DEC_F_SUFFIX, 0, "shr" },
	{ 0xD3, 1, 7, I386DEC_Z_V, I386DEC_S_E_CL, I386DEC_F_SUFFIX, 0, "sar" },

	/* INT3 (CC) is the one-byte form of INT 3. */
	{ 0xCC, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_INT3, 0, 0, "int" },

	/* RET Iw (C2), RET (C3), MOV Eb,Ib (C6 /0), MOV Ev,Iz (C7 /0), LEAVE (C9), INT Ib (CD). */
	{ 0xC2, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_RET_I, 0, 0, "ret" },
	{ 0xC3, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_NONE, 0, 0, "ret" },
	{ 0xC6, 1, 0, I386DEC_Z_B, I386DEC_S_MI, I386DEC_F_SUFFIX, 0, "mov" },
	{ 0xC7, 1, 0, I386DEC_Z_V, I386DEC_S_MI, I386DEC_F_SUFFIX, 0, "mov" },
	{ 0xC9, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_NONE, 0, 0, "leave" },
	{ 0xCD, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_INT, 0, 0, "int" },

	/* CALL Jz (E8), JMP Jz (E9), JMP Jb (EB), HLT (F4). */
	{ 0xE8, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_REL32, 0, 0, "call" },
	{ 0xE9, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_REL32, 0, 0, "jmp" },
	{ 0xEB, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_REL8, 0, 0, "jmp" },
	{ 0xF4, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_NONE, 0, 0, "hlt" },

	/* Group 3 (F6, F7): TEST /0 with an immediate, NOT /2, NEG /3, MUL /4, IMUL /5, DIV /6, IDIV /7. */
	{ 0xF6, 1, 0, I386DEC_Z_B, I386DEC_S_MI, I386DEC_F_SUFFIX, 0, "test" },
	{ 0xF6, 1, 2, I386DEC_Z_B, I386DEC_S_E, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "not" },
	{ 0xF6, 1, 3, I386DEC_Z_B, I386DEC_S_E, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "neg" },
	{ 0xF6, 1, 4, I386DEC_Z_B, I386DEC_S_E, I386DEC_F_SUFFIX, 0, "mul" },
	{ 0xF6, 1, 5, I386DEC_Z_B, I386DEC_S_E, I386DEC_F_SUFFIX, 0, "imul" },
	{ 0xF6, 1, 6, I386DEC_Z_B, I386DEC_S_E, I386DEC_F_SUFFIX, 0, "div" },
	{ 0xF6, 1, 7, I386DEC_Z_B, I386DEC_S_E, I386DEC_F_SUFFIX, 0, "idiv" },
	{ 0xF7, 1, 0, I386DEC_Z_V, I386DEC_S_MI, I386DEC_F_SUFFIX, 0, "test" },
	{ 0xF7, 1, 2, I386DEC_Z_V, I386DEC_S_E, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "not" },
	{ 0xF7, 1, 3, I386DEC_Z_V, I386DEC_S_E, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "neg" },
	{ 0xF7, 1, 4, I386DEC_Z_V, I386DEC_S_E, I386DEC_F_SUFFIX, 0, "mul" },
	{ 0xF7, 1, 5, I386DEC_Z_V, I386DEC_S_E, I386DEC_F_SUFFIX, 0, "imul" },
	{ 0xF7, 1, 6, I386DEC_Z_V, I386DEC_S_E, I386DEC_F_SUFFIX, 0, "div" },
	{ 0xF7, 1, 7, I386DEC_Z_V, I386DEC_S_E, I386DEC_F_SUFFIX, 0, "idiv" },

	/* Group 4 (FE): INC /0, DEC /1.  Group 5 (FF): INC /0, DEC /1, CALL near /2, JMP near /4, PUSH /6. */
	{ 0xFE, 1, 0, I386DEC_Z_B, I386DEC_S_E, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "inc" },
	{ 0xFE, 1, 1, I386DEC_Z_B, I386DEC_S_E, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "dec" },
	{ 0xFF, 1, 0, I386DEC_Z_V, I386DEC_S_E, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "inc" },
	{ 0xFF, 1, 1, I386DEC_Z_V, I386DEC_S_E, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "dec" },
	{ 0xFF, 1, 2, I386DEC_Z_32, I386DEC_S_E_INDIRECT, 0, 0, "call" },
	{ 0xFF, 1, 4, I386DEC_Z_32, I386DEC_S_E_INDIRECT, 0, 0, "jmp" },
	{ 0xFF, 1, 6, I386DEC_Z_32, I386DEC_S_E, I386DEC_F_SUFFIX, 0, "push" }
};

/*
 * The instructions of the two-byte opcode map (0F and a second byte).
 *
 * Values referenced: [SDM2] Appendix A "Opcode Map", A.3 Table A-3 "Two-byte Opcode Map: 00H - 77H (First Byte is 0FH)" and Table A-4 "Two-byte Opcode Map: 08H - FFH (First Byte is 0FH)"; and the pages UD2 (0F 0B), CMOVcc (0F 40 to 4F), Jcc (0F 80 to 8F), SETcc (0F 90 to 9F), SHLD (0F A4), SHRD (0F AC), IMUL (0F AF), CMPXCHG (0F B0, B1), MOVZX (0F B6, B7), MOVSX (0F BE, BF), XADD (0F C0, C1), CMPXCHG8B (0F C7 /1, Group 9), BSWAP (0F C8 to CF).
 */
static const struct i386dec_entry i386dec_two_byte_map[] = {
	/* UD2 (0F 0B). */
	{ 0x0B, 1, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_NONE, 0, 0, "ud2" },

	/* CMOVcc Gv,Ev (0F 40 to 4F): a Pentium Pro instruction. */
	{ 0x40, 16, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_RM, I386DEC_F_CONDITION | I386DEC_F_SUFFIX, 0, "cmov" },

	/* Jcc Jz (0F 80 to 8F) and SETcc Eb (0F 90 to 9F). */
	{ 0x80, 16, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_REL32, I386DEC_F_CONDITION, 0, "j" },
	{ 0x90, 16, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_SETCC, I386DEC_F_CONDITION, 0, "set" },

	/* SHLD Ev,Gv,Ib (0F A4), SHRD Ev,Gv,Ib (0F AC), IMUL Gv,Ev (0F AF). */
	{ 0xA4, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_SHD_I, I386DEC_F_SUFFIX, 0, "shld" },
	{ 0xAC, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_SHD_I, I386DEC_F_SUFFIX, 0, "shrd" },
	{ 0xAF, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_RM, I386DEC_F_SUFFIX, 0, "imul" },

	/* CMPXCHG Eb,Gb and Ev,Gv (0F B0, B1): 486. */
	{ 0xB0, 1, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_MR, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "cmpxchg" },
	{ 0xB1, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MR, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "cmpxchg" },

	/* MOVZX Gv,Eb and Gv,Ew (0F B6, B7), MOVSX Gv,Eb and Gv,Ew (0F BE, BF). */
	{ 0xB6, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MOVX, I386DEC_F_MOVX_NAME, 1, "movz" },
	{ 0xB7, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MOVX, I386DEC_F_MOVX_NAME, 2, "movz" },
	{ 0xBE, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MOVX, I386DEC_F_MOVX_NAME, 1, "movs" },
	{ 0xBF, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MOVX, I386DEC_F_MOVX_NAME, 2, "movs" },

	/* XADD Eb,Gb and Ev,Gv (0F C0, C1): 486. */
	{ 0xC0, 1, I386DEC_ANY_DIGIT, I386DEC_Z_B, I386DEC_S_MR, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "xadd" },
	{ 0xC1, 1, I386DEC_ANY_DIGIT, I386DEC_Z_V, I386DEC_S_MR, I386DEC_F_SUFFIX | I386DEC_F_LOCK, 0, "xadd" },

	/* CMPXCHG8B m64 (0F C7 /1): Pentium. */
	{ 0xC7, 1, 1, I386DEC_Z_32, I386DEC_S_E, I386DEC_F_MEM_ONLY | I386DEC_F_LOCK, 0, "cmpxchg8b" },

	/* BSWAP r32 (0F C8 to CF): 486. */
	{ 0xC8, 8, I386DEC_ANY_DIGIT, I386DEC_Z_32, I386DEC_S_PLUS_R, I386DEC_F_SUFFIX, 0, "bswap" }
};

/*
 * The x87 instructions with a memory operand, by escape byte and the nnn field of the ModRM byte.
 *
 * Values referenced: [SDM2] Appendix A "Opcode Map", A.4 "Escape Opcode Instructions", Tables A-7 to A-14 (the opcode maps of the escapes D8 to DF when the ModR/M byte is below C0): the D8 and DC rows are the arithmetic on a 32-bit and a 64-bit float, D9 /0 FLD m32fp, /2 FST, /3 FSTP, /5 FLDCW, /7 FNSTCW, DB /0 FILD m32int, /3 FISTP, DD /0 FLD m64fp, /2 FST, /3 FSTP, /7 FNSTSW, DF /0 FILD m16int, /3 FISTP, /5 FILD m64int, /7 FISTP.  The suffix of the memory form is s for 32-bit floats and 16-bit integers, l for 64-bit floats and 32-bit integers, ll for 64-bit integers.
 */
static const struct i386dec_x87_memory i386dec_x87_memory_map[] = {
	{ 0xD8, 0, "fadds" },
	{ 0xD8, 1, "fmuls" },
	{ 0xD8, 4, "fsubs" },
	{ 0xD8, 5, "fsubrs" },
	{ 0xD8, 6, "fdivs" },
	{ 0xD8, 7, "fdivrs" },
	{ 0xD9, 0, "flds" },
	{ 0xD9, 2, "fsts" },
	{ 0xD9, 3, "fstps" },
	{ 0xD9, 5, "fldcw" },
	{ 0xD9, 7, "fnstcw" },
	{ 0xDB, 0, "fildl" },
	{ 0xDB, 3, "fistpl" },
	{ 0xDC, 0, "faddl" },
	{ 0xDC, 1, "fmull" },
	{ 0xDC, 4, "fsubl" },
	{ 0xDC, 5, "fsubrl" },
	{ 0xDC, 6, "fdivl" },
	{ 0xDC, 7, "fdivrl" },
	{ 0xDD, 0, "fldl" },
	{ 0xDD, 2, "fstl" },
	{ 0xDD, 3, "fstpl" },
	{ 0xDD, 7, "fnstsw" },
	{ 0xDF, 0, "filds" },
	{ 0xDF, 3, "fistps" },
	{ 0xDF, 5, "fildll" },
	{ 0xDF, 7, "fistpll" }
};

/*
 * The x87 instructions with a register operand (a ModRM byte of C0 and above), by escape byte and run of ModRM bytes.
 *
 * The names of the forms with %st(i) as the destination (DC and DE, E0 and above) follow the GNU assembler's AT&T convention, in which the subtract and divide mnemonics of those forms are the reverse of the manual's: DC E0+i is written fsub (the manual's FSUBR ST(i),ST(0)), DC E8+i fsubr (FSUB), DC F0+i fdiv (FDIVR), DC F8+i fdivr (FDIV), and likewise DE E0+i fsubp, DE E8+i fsubrp, DE F0+i fdivp, DE F8+i fdivrp.  The forms with %st as the destination (D8) keep the manual's names.  The text so reads back through the GNU assembler to the same bytes.
 *
 * Values referenced: [SDM2] Appendix A, A.4 "Escape Opcode Instructions" Tables A-7 to A-14 (the register rows), and the pages FADD/FADDP/FIADD (D8 C0+i, DC C0+i, DE C0+i), FMUL (C8), FCOM/FCOMP/FCOMPP (D8 D0+i, D8 D8+i, DE D9), FSUB (D8 E0+i, DC E8+i, DE E8+i), FSUBR (D8 E8+i, DC E0+i, DE E0+i), FDIV (D8 F0+i, DC F8+i, DE F8+i), FDIVR (D8 F8+i, DC F0+i, DE F0+i), FLD ST(i) (D9 C0+i), FXCH (D9 C8+i), FCHS (D9 E0), FABS (D9 E1), FLD1 (D9 E8), FLDZ (D9 EE), FUCOMPP (DA E9), FST/FSTP ST(i) (DD D0+i, D8+i), FUCOM/FUCOMP (DD E0+i, E8+i), FNSTSW AX (DF E0), FUCOMIP (DF E8+i), FCOMIP (DF F0+i).
 */
static const struct i386dec_x87_register i386dec_x87_register_map[] = {
	{ 0xD8, 0xC0, 8, I386DEC_X_STI_ST, "fadd" },
	{ 0xD8, 0xC8, 8, I386DEC_X_STI_ST, "fmul" },
	{ 0xD8, 0xD0, 8, I386DEC_X_ST_I, "fcom" },
	{ 0xD8, 0xD8, 8, I386DEC_X_ST_I, "fcomp" },
	{ 0xD8, 0xE0, 8, I386DEC_X_STI_ST, "fsub" },
	{ 0xD8, 0xE8, 8, I386DEC_X_STI_ST, "fsubr" },
	{ 0xD8, 0xF0, 8, I386DEC_X_STI_ST, "fdiv" },
	{ 0xD8, 0xF8, 8, I386DEC_X_STI_ST, "fdivr" },
	{ 0xD9, 0xC0, 8, I386DEC_X_ST_I, "fld" },
	{ 0xD9, 0xC8, 8, I386DEC_X_ST_I, "fxch" },
	{ 0xD9, 0xE0, 1, I386DEC_X_NONE, "fchs" },
	{ 0xD9, 0xE1, 1, I386DEC_X_NONE, "fabs" },
	{ 0xD9, 0xE8, 1, I386DEC_X_NONE, "fld1" },
	{ 0xD9, 0xEE, 1, I386DEC_X_NONE, "fldz" },
	{ 0xDA, 0xE9, 1, I386DEC_X_NONE, "fucompp" },
	{ 0xDC, 0xC0, 8, I386DEC_X_ST_STI, "fadd" },
	{ 0xDC, 0xC8, 8, I386DEC_X_ST_STI, "fmul" },
	{ 0xDC, 0xE0, 8, I386DEC_X_ST_STI, "fsub" },
	{ 0xDC, 0xE8, 8, I386DEC_X_ST_STI, "fsubr" },
	{ 0xDC, 0xF0, 8, I386DEC_X_ST_STI, "fdiv" },
	{ 0xDC, 0xF8, 8, I386DEC_X_ST_STI, "fdivr" },
	{ 0xDD, 0xD0, 8, I386DEC_X_ST_I, "fst" },
	{ 0xDD, 0xD8, 8, I386DEC_X_ST_I, "fstp" },
	{ 0xDD, 0xE0, 8, I386DEC_X_ST_I, "fucom" },
	{ 0xDD, 0xE8, 8, I386DEC_X_ST_I, "fucomp" },
	{ 0xDE, 0xC0, 8, I386DEC_X_ST_STI, "faddp" },
	{ 0xDE, 0xC8, 8, I386DEC_X_ST_STI, "fmulp" },
	{ 0xDE, 0xD9, 1, I386DEC_X_NONE, "fcompp" },
	{ 0xDE, 0xE0, 8, I386DEC_X_ST_STI, "fsubp" },
	{ 0xDE, 0xE8, 8, I386DEC_X_ST_STI, "fsubrp" },
	{ 0xDE, 0xF0, 8, I386DEC_X_ST_STI, "fdivp" },
	{ 0xDE, 0xF8, 8, I386DEC_X_ST_STI, "fdivrp" },
	{ 0xDF, 0xE0, 1, I386DEC_X_AX, "fnstsw" },
	{ 0xDF, 0xE8, 8, I386DEC_X_STI_ST, "fucomip" },
	{ 0xDF, 0xF0, 8, I386DEC_X_STI_ST, "fcomip" }
};

/* Forward declarations of the static functions. */
static int i386dec_prefixes(struct i386dec_state *state);
static int i386dec_take(struct i386dec_state *state, unsigned count, unsigned long *value);
static void i386dec_cat(struct i386dec_state *state, char *buffer, size_t size, const char *string);
static void i386dec_cat_unsigned(struct i386dec_state *state, char *buffer, size_t size, unsigned long value);
static void i386dec_cat_signed(struct i386dec_state *state, char *buffer, size_t size, unsigned long value, unsigned count);
static int i386dec_modrm(struct i386dec_state *state);
static void i386dec_register_text(struct i386dec_state *state, char *buffer, size_t size, unsigned size_bytes, unsigned number);
static void i386dec_rm_text(struct i386dec_state *state, char *buffer, size_t size, unsigned size_bytes);
static int i386dec_immediate(struct i386dec_state *state, unsigned count, int is_signed, char *buffer, size_t size);
static int i386dec_absolute(struct i386dec_state *state, char *buffer, size_t size);
static int i386dec_relative(struct i386dec_state *state, unsigned count, char *buffer, size_t size);
static int i386dec_operand_size(const struct i386dec_state *state, const struct i386dec_entry *entry, unsigned *size_bytes);
static int i386dec_shape_has_modrm(unsigned shape);
static int i386dec_find(const struct i386dec_entry *table, size_t count, unsigned opcode, int digit, const struct i386dec_entry **found);
static int i386dec_check_lock(struct i386dec_state *state, const struct i386dec_entry *entry);
static void i386dec_name(struct i386dec_state *state, const struct i386dec_entry *entry, unsigned opcode, unsigned size_bytes);
static int i386dec_operands(struct i386dec_state *state, const struct i386dec_entry *entry, unsigned opcode, unsigned size_bytes);
static int i386dec_entry_decode(struct i386dec_state *state, const struct i386dec_entry *entry, unsigned opcode);
static int i386dec_one_byte(struct i386dec_state *state, unsigned opcode);
static int i386dec_two_byte(struct i386dec_state *state);
static int i386dec_x87(struct i386dec_state *state, unsigned escape);
static int i386dec_compose(const struct i386dec_state *state, char *text, size_t text_size);

/*
 * Decodes the instruction at bytes into its canonical AT&T text: 0 with text and *inst_length set, or -1 for an encoding outside the subset, one that runs past length, or a text longer than text_size.
 */
int
i386dec_decode(
	const unsigned char *bytes,
	size_t length,
	char *text,
	size_t text_size,
	unsigned *inst_length)
{
	struct i386dec_state state;
	unsigned long opcode_byte;
	unsigned opcode;
	int status;

	/* Starts a decode with nothing read and no text. */
	memset(&state, 0, sizeof(state));
	state.bytes = bytes;
	state.length = length;

	/* Reads the prefixes. */
	status = i386dec_prefixes(&state);
	if (status != 0)
		return -1;

	/* Reads the first opcode byte. */
	status = i386dec_take(&state, 1, &opcode_byte);
	if (status != 0)
		return -1;
	opcode = (unsigned)opcode_byte;

	/* Chooses the map: 0F starts the two-byte map, D8 to DF are the x87 escapes, the rest are the one-byte map. */
	if (opcode == 0x0F) {
		status = i386dec_two_byte(&state);
	} else if (opcode >= 0xD8 && opcode <= 0xDF) {
		status = i386dec_x87(&state, opcode);
	} else {
		status = i386dec_one_byte(&state, opcode);
	}
	if (status != 0)
		return -1;

	/* The processor refuses an instruction of more than fifteen bytes. */
	if (state.position > I386DEC_MAX_LENGTH)
		return -1;

	/* A lock prefix the instruction did not take, or a segment prefix with no memory operand to apply to, is not an encoding of the subset. */
	if (state.lock && !state.lock_taken)
		return -1;
	if (state.segment && !state.memory_used)
		return -1;

	/* An operand or a name that did not fit its buffer is a text the decoder cannot give. */
	if (state.overflow)
		return -1;

	/* Writes the text into the caller's buffer. */
	status = i386dec_compose(&state, text, text_size);
	if (status != 0)
		return -1;

	/* Publishes the length. */
	*inst_length = (unsigned)state.position;

	/* Succeeded: the instruction is decoded. */
	return 0;
}

/*
 * Reads the prefixes F0, 65 and 66 in any order, each at most once.
 *
 * Values referenced: [SDM2] Chapter 2.1.1 "Instruction Prefixes" (the groups: lock and repeat, segment override, operand-size override, address-size override); 65 is the GS segment override, 66 the operand-size override, F0 LOCK.  The repeat prefixes, the other segment overrides and 67 belong to instructions outside the subset, so they are left for the opcode lookup to refuse; a prefix written twice is refused.
 */
static int
i386dec_prefixes(
	struct i386dec_state *state)
{
	unsigned prefix;
	int more;

	/* Reads prefixes until a byte is not one of them. */
	more = 1;
	while (more) {
		/* The opcode would run past the bytes. */
		if (state->position >= state->length)
			return -1;
		prefix = state->bytes[state->position];

		/* Takes the prefix into the state, or leaves the loop at the opcode byte. */
		if (prefix == 0xF0) {
			if (state->lock)
				return -1;
			state->lock = 1;
			state->position++;
		} else if (prefix == 0x65) {
			if (state->segment)
				return -1;
			state->segment = 1;
			state->position++;
		} else if (prefix == 0x66) {
			if (state->size_prefix)
				return -1;
			state->size_prefix = 1;
			state->position++;
		} else {
			more = 0;
		}
	}

	/* Succeeded: the prefixes are read. */
	return 0;
}

/*
 * Takes count bytes (at most 4) little endian from the instruction: 0, or -1 when they run past the bytes.
 */
static int
i386dec_take(
	struct i386dec_state *state,
	unsigned count,
	unsigned long *value)
{
	unsigned long result;
	unsigned index;

	/* Refuses a field that runs past the end of the bytes. */
	if (state->length - state->position < count)
		return -1;

	/* Assembles the little-endian value. */
	result = 0;
	for (index = 0;
	     index < count;
	     index++)
		result |= (unsigned long)state->bytes[state->position + index] << (8 * index);
	state->position += count;
	*value = result;

	/* Succeeded: the field is read. */
	return 0;
}

/*
 * Appends string to the text in buffer, and notes an overflow when it does not fit.
 */
static void
i386dec_cat(
	struct i386dec_state *state,
	char *buffer,
	size_t size,
	const char *string)
{
	size_t used;
	size_t add;

	/* Measures what is there and what is added. */
	used = strlen(buffer);
	add = strlen(string);

	/* Notes a string that does not fit, with room for the end of the text. */
	if (used + add + 1 > size) {
		state->overflow = 1;
		return;
	}

	/* Copies the string with its end. */
	memcpy(buffer + used, string, add + 1);
}

/*
 * Appends the decimal digits of value to the text in buffer.
 */
static void
i386dec_cat_unsigned(
	struct i386dec_state *state,
	char *buffer,
	size_t size,
	unsigned long value)
{
	char digits[24];
	unsigned count;
	unsigned index;
	char text[24];

	/* Writes the digits least significant first; zero is one digit. */
	count = 0;
	do {
		digits[count] = (char)('0' + (unsigned)(value % 10UL));
		count++;
		value /= 10UL;
	} while (value != 0);

	/* Reverses them into reading order. */
	for (index = 0;
	     index < count;
	     index++)
		text[index] = digits[count - 1 - index];
	text[count] = '\0';

	/* Appends the text. */
	i386dec_cat(state, buffer, size, text);
}

/*
 * Appends the value of the low count bytes of value read as a signed number, in decimal.
 */
static void
i386dec_cat_signed(
	struct i386dec_state *state,
	char *buffer,
	size_t size,
	unsigned long value,
	unsigned count)
{
	unsigned long mask;
	unsigned long sign_bit;
	unsigned long magnitude;

	/* Keeps the bits of the field and finds its sign bit. */
	mask = 0xFFUL;
	if (count == 2)
		mask = 0xFFFFUL;
	if (count == 4)
		mask = 0xFFFFFFFFUL;
	value &= mask;
	sign_bit = (mask >> 1) + 1UL;

	/* A non-negative field is its own value. */
	if ((value & sign_bit) == 0) {
		i386dec_cat_unsigned(state, buffer, size, value);
		return;
	}

	/* A negative field has the magnitude of its two's complement. */
	magnitude = ((~value) & mask) + 1UL;
	i386dec_cat(state, buffer, size, "-");
	i386dec_cat_unsigned(state, buffer, size, magnitude);
}

/*
 * Reads the ModRM byte, the SIB byte and the displacement, and writes the text of the memory operand when the byte names memory.
 *
 * Values referenced: [SDM2] Chapter 2.1.3 "ModR/M and SIB Bytes" and 2.1.5 "Addressing-Mode Encoding of ModR/M and SIB Bytes" Table 2-2 (32-bit addressing forms of the ModR/M byte: mod 00 rm 101 is a 32-bit displacement alone, rm 100 is followed by a SIB byte, mod 01 and 10 add an 8-bit and a 32-bit displacement) and Table 2-3 (32-bit addressing forms with the SIB byte: scale in bits 7 and 6, index in 5 to 3 with 100 meaning no index, base in 2 to 0 with 101 and mod 00 meaning a 32-bit displacement and no base).
 */
static int
i386dec_modrm(
	struct i386dec_state *state)
{
	unsigned long byte;
	unsigned long field;
	unsigned scale_bits;
	unsigned index_field;
	unsigned base_field;
	unsigned displacement_size;
	unsigned long displacement;
	int base;
	int index;
	unsigned scale;
	int status;

	/* Reads the ModRM byte and splits it into mod, reg and rm. */
	status = i386dec_take(state, 1, &byte);
	if (status != 0)
		return -1;
	state->mod = (unsigned)(byte >> 6) & 3U;
	state->reg_field = (unsigned)(byte >> 3) & 7U;
	state->rm_field = (unsigned)byte & 7U;

	/* A register direct operand has nothing more to read. */
	if (state->mod == 3)
		return 0;

	/* Starts with no base, no index, a scale of one and no displacement; mod 01 and 10 have a displacement of one and four bytes. */
	base = -1;
	index = -1;
	scale = 1;
	displacement = 0;
	displacement_size = 0;
	if (state->mod == 1)
		displacement_size = 1;
	if (state->mod == 2)
		displacement_size = 4;

	/* Chooses base and index: from the SIB byte when rm is 100, a lone displacement for mod 00 with rm 101, otherwise the rm register. */
	if (state->rm_field == 4) {
		status = i386dec_take(state, 1, &byte);
		if (status != 0)
			return -1;
		scale_bits = (unsigned)(byte >> 6) & 3U;
		index_field = (unsigned)(byte >> 3) & 7U;
		base_field = (unsigned)byte & 7U;

		/* The index: 100 is no index (and the scale is then ignored). */
		if (index_field != 4) {
			index = (int)index_field;
			scale = 1U << scale_bits;
		}

		/* The base: 101 with mod 00 is no base and a 32-bit displacement. */
		if (base_field == 5 && state->mod == 0) {
			displacement_size = 4;
		} else {
			base = (int)base_field;
		}
	} else if (state->rm_field == 5 && state->mod == 0) {
		displacement_size = 4;
	} else {
		base = (int)state->rm_field;
	}

	/* Reads the displacement. */
	if (displacement_size != 0) {
		status = i386dec_take(state, displacement_size, &field);
		if (status != 0)
			return -1;
		displacement = field;
	}

	/* Starts the text with the segment override when there is one. */
	state->memory[0] = '\0';
	if (state->segment)
		i386dec_cat(state, state->memory, sizeof(state->memory), "%gs:");

	/* A displacement alone is written even when it is zero; with a base or an index a zero displacement is left out. */
	if (base < 0 && index < 0) {
		i386dec_cat_signed(state, state->memory, sizeof(state->memory), displacement, 4);
		return 0;
	}
	if (displacement_size != 0) {
		field = displacement;
		if (displacement_size == 1)
			field &= 0xFFUL;
		if (field != 0)
			i386dec_cat_signed(state, state->memory, sizeof(state->memory), displacement, displacement_size);
	}

	/* Writes (base,index,scale): the base when there is one, then the index and its scale when there is an index. */
	i386dec_cat(state, state->memory, sizeof(state->memory), "(");
	if (base >= 0) {
		i386dec_cat(state, state->memory, sizeof(state->memory), "%");
		i386dec_cat(state, state->memory, sizeof(state->memory), i386dec_names32[base]);
	}
	if (index >= 0) {
		i386dec_cat(state, state->memory, sizeof(state->memory), ",%");
		i386dec_cat(state, state->memory, sizeof(state->memory), i386dec_names32[index]);
		i386dec_cat(state, state->memory, sizeof(state->memory), ",");
		i386dec_cat_unsigned(state, state->memory, sizeof(state->memory), scale);
	}
	i386dec_cat(state, state->memory, sizeof(state->memory), ")");

	/* Succeeded: the ModRM byte and what follows it are read. */
	return 0;
}

/*
 * Writes the text of a general register of size_bytes (1, 2 or 4) bytes.
 */
static void
i386dec_register_text(
	struct i386dec_state *state,
	char *buffer,
	size_t size,
	unsigned size_bytes,
	unsigned number)
{
	const char *name;

	/* Chooses the name of the register in the width of the operation. */
	if (size_bytes == 1) {
		name = i386dec_names8[number & 7U];
	} else if (size_bytes == 2) {
		name = i386dec_names16[number & 7U];
	} else {
		name = i386dec_names32[number & 7U];
	}

	/* Writes the register with its percent sign. */
	buffer[0] = '\0';
	i386dec_cat(state, buffer, size, "%");
	i386dec_cat(state, buffer, size, name);
}

/*
 * Writes the text of the r/m operand: the register named by rm for mod 3, otherwise the memory operand.
 */
static void
i386dec_rm_text(
	struct i386dec_state *state,
	char *buffer,
	size_t size,
	unsigned size_bytes)
{
	/* A register operand is named in the width of the operation. */
	if (state->mod == 3) {
		i386dec_register_text(state, buffer, size, size_bytes, state->rm_field);
		return;
	}

	/* A memory operand is the text built from the ModRM and SIB bytes, and the segment prefix is spent on it. */
	state->memory_used = 1;
	buffer[0] = '\0';
	i386dec_cat(state, buffer, size, state->memory);
}

/*
 * Reads an immediate of count bytes and writes it as $ and a decimal, signed or unsigned: 0, or -1 when it runs past the bytes.
 */
static int
i386dec_immediate(
	struct i386dec_state *state,
	unsigned count,
	int is_signed,
	char *buffer,
	size_t size)
{
	unsigned long value;
	int status;

	/* Reads the field. */
	status = i386dec_take(state, count, &value);
	if (status != 0)
		return -1;

	/* Writes the dollar sign and the value as the field is read. */
	buffer[0] = '\0';
	i386dec_cat(state, buffer, size, "$");
	if (is_signed) {
		i386dec_cat_signed(state, buffer, size, value, count);
	} else {
		i386dec_cat_unsigned(state, buffer, size, value);
	}

	/* Succeeded: the immediate is read. */
	return 0;
}

/*
 * Reads a 32-bit absolute address (the moffs of A0 to A3) and writes it as a memory operand, with the segment override when there is one: 0, or -1 when it runs past the bytes.
 *
 * Values referenced: [SDM2] MOV page (A0 to A3: MOV AL,moffs8; MOV eAX,moffs; the offset is the size of the address, 32 bits here, and the operand-size prefix changes only the size of the data).
 */
static int
i386dec_absolute(
	struct i386dec_state *state,
	char *buffer,
	size_t size)
{
	unsigned long value;
	int status;

	/* Reads the 32-bit offset. */
	status = i386dec_take(state, 4, &value);
	if (status != 0)
		return -1;

	/* Writes the offset as a lone displacement, after the segment override. */
	buffer[0] = '\0';
	if (state->segment)
		i386dec_cat(state, buffer, size, "%gs:");
	i386dec_cat_signed(state, buffer, size, value, 4);

	/* The segment override is spent on this memory operand. */
	state->memory_used = 1;

	/* Succeeded: the address is read. */
	return 0;
}

/*
 * Reads a relative displacement of count bytes and writes the target as .+N or .-N from the start of the instruction: 0, or -1 when it runs past the bytes.
 *
 * The displacement is relative to the end of the instruction, which is where the displacement ends, so the target from the start is the length plus the displacement.
 */
static int
i386dec_relative(
	struct i386dec_state *state,
	unsigned count,
	char *buffer,
	size_t size)
{
	unsigned long value;
	unsigned long mask;
	unsigned long sign_bit;
	unsigned long magnitude;
	unsigned long total;
	int status;

	/* Reads the displacement. */
	status = i386dec_take(state, count, &value);
	if (status != 0)
		return -1;

	/* Finds the bits and the sign bit of the field. */
	mask = 0xFFUL;
	if (count == 4)
		mask = 0xFFFFFFFFUL;
	value &= mask;
	sign_bit = (mask >> 1) + 1UL;

	/* Starts the text with the dot. */
	buffer[0] = '\0';
	i386dec_cat(state, buffer, size, ".");

	/* A forward displacement adds to the length of the instruction. */
	if ((value & sign_bit) == 0) {
		total = (unsigned long)state->position + value;
		i386dec_cat(state, buffer, size, "+");
		i386dec_cat_unsigned(state, buffer, size, total);
		return 0;
	}

	/* A backward displacement subtracts its magnitude from the length: the target is after the start when the magnitude is not more than the length. */
	magnitude = ((~value) & mask) + 1UL;
	if (magnitude > state->position) {
		total = magnitude - (unsigned long)state->position;
		i386dec_cat(state, buffer, size, "-");
	} else {
		total = (unsigned long)state->position - magnitude;
		i386dec_cat(state, buffer, size, "+");
	}
	i386dec_cat_unsigned(state, buffer, size, total);

	/* Succeeded: the target is written. */
	return 0;
}

/*
 * Chooses the operand size of an entry in bytes: 0 with the size, or -1 when the operand-size prefix is not allowed for it.
 */
static int
i386dec_operand_size(
	const struct i386dec_state *state,
	const struct i386dec_entry *entry,
	unsigned *size_bytes)
{
	/* A byte operation has one size and takes no 66. */
	if (entry->size_class == I386DEC_Z_B) {
		if (state->size_prefix)
			return -1;
		*size_bytes = 1;
		return 0;
	}

	/* An operation of the operand size is 16 bits with 66, otherwise 32. */
	if (entry->size_class == I386DEC_Z_V) {
		*size_bytes = 4;
		if (state->size_prefix)
			*size_bytes = 2;
		return 0;
	}

	/* An operation of a fixed size takes no 66. */
	if (state->size_prefix)
		return -1;
	*size_bytes = 4;

	/* Succeeded: the size is chosen. */
	return 0;
}

/*
 * Tells whether the operands of a shape are read with a ModRM byte.
 */
static int
i386dec_shape_has_modrm(
	unsigned shape)
{
	/* The shapes without a ModRM byte have operands in the opcode byte, in an immediate, or in none. */
	switch (shape) {
	case I386DEC_S_NONE:
	case I386DEC_S_ACC_I:
	case I386DEC_S_PLUS_R:
	case I386DEC_S_XCHG_ACC:
	case I386DEC_S_MOFFS_LOAD:
	case I386DEC_S_MOFFS_STORE:
	case I386DEC_S_INT3:
	case I386DEC_S_MOV_B_IMM:
	case I386DEC_S_MOV_V_IMM:
	case I386DEC_S_REL8:
	case I386DEC_S_REL32:
	case I386DEC_S_INT:
	case I386DEC_S_RET_I:
	case I386DEC_S_PUSH_I32:
	case I386DEC_S_PUSH_I8:
		return 0;
	default:
		break;
	}

	/* Every other shape reads its operands from the ModRM byte. */
	return 1;
}

/*
 * Finds the row of a table for an opcode byte and a /digit (negative when the opcode has no group): 0 when found, -1 when the table has none.
 */
static int
i386dec_find(
	const struct i386dec_entry *table,
	size_t count,
	unsigned opcode,
	int digit,
	const struct i386dec_entry **found)
{
	size_t index;

	/* Looks for the first row whose opcode run and digit fit. */
	for (index = 0;
	     index < count;
	     index++) {
		if (opcode < table[index].opcode)
			continue;
		if (opcode >= (unsigned)table[index].opcode + table[index].span)
			continue;
		if (table[index].digit != I386DEC_ANY_DIGIT && table[index].digit != digit)
			continue;
		*found = &table[index];
		return 0;
	}

	/* The table has no such instruction. */
	return -1;
}

/*
 * Takes the lock prefix when the instruction accepts it with a memory destination: 0, or -1 when a lock prefix is there and not acceptable.
 *
 * Values referenced: [SDM2] LOCK page (the instructions the prefix may precede: ADD, ADC, AND, BTC, BTR, BTS, CMPXCHG, CMPXCHG8B, DEC, INC, NEG, NOT, OR, SBB, SUB, XOR, XADD and XCHG, with a memory operand that is the destination; any other use is #UD).
 */
static int
i386dec_check_lock(
	struct i386dec_state *state,
	const struct i386dec_entry *entry)
{
	/* No lock prefix is nothing to check. */
	if (!state->lock)
		return 0;

	/* The instruction must be one that takes the prefix, and name memory. */
	if ((entry->flags & I386DEC_F_LOCK) == 0)
		return -1;
	if (state->mod == 3)
		return -1;

	/* The prefix is part of the instruction: it is written in the text. */
	state->lock_taken = 1;

	/* Succeeded: the lock prefix is accepted. */
	return 0;
}

/*
 * Writes the mnemonic: the name, the condition, and the suffix of the operation size.
 */
static void
i386dec_name(
	struct i386dec_state *state,
	const struct i386dec_entry *entry,
	unsigned opcode,
	unsigned size_bytes)
{
	char suffix[2];

	/* Starts with the name of the row. */
	state->name[0] = '\0';
	i386dec_cat(state, state->name, sizeof(state->name), entry->name);

	/* Appends the condition named by the low four bits of the opcode. */
	if ((entry->flags & I386DEC_F_CONDITION) != 0)
		i386dec_cat(state, state->name, sizeof(state->name), i386dec_conditions[opcode & 15U]);

	/* Appends the letter of the source size of movzx and movsx: b or w. */
	if ((entry->flags & I386DEC_F_MOVX_NAME) != 0) {
		suffix[0] = 'b';
		if (entry->source_size == 2)
			suffix[0] = 'w';
		suffix[1] = '\0';
		i386dec_cat(state, state->name, sizeof(state->name), suffix);
	}

	/* Appends the letter of the operation size: b, w or l. */
	if ((entry->flags & (I386DEC_F_SUFFIX | I386DEC_F_MOVX_NAME)) != 0) {
		suffix[0] = 'l';
		if (size_bytes == 1)
			suffix[0] = 'b';
		if (size_bytes == 2)
			suffix[0] = 'w';
		suffix[1] = '\0';
		i386dec_cat(state, state->name, sizeof(state->name), suffix);
	}
}

/*
 * Reads the operands of an entry from the ModRM byte (already read when the shape has one), the opcode byte and the immediates that follow, and writes their text in AT&T order.
 */
static int
i386dec_operands(
	struct i386dec_state *state,
	const struct i386dec_entry *entry,
	unsigned opcode,
	unsigned size_bytes)
{
	unsigned immediate_size;
	unsigned source_size;
	int status;

	/* An immediate of the operation size is one byte for a byte operation, two for 16 bits and four for 32 bits. */
	immediate_size = size_bytes;

	/* Reads the operands of the shape. */
	switch (entry->shape) {
	case I386DEC_S_NONE:
		state->operand_count = 0;
		break;

	case I386DEC_S_MR:
		/* The reg field is the source and r/m the destination. */
		state->operand_count = 2;
		i386dec_register_text(state, state->operand[0], I386DEC_OPERAND_SIZE, size_bytes, state->reg_field);
		i386dec_rm_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes);
		break;

	case I386DEC_S_RM:
		/* The r/m operand is the source and the reg field the destination. */
		state->operand_count = 2;
		i386dec_rm_text(state, state->operand[0], I386DEC_OPERAND_SIZE, size_bytes);
		i386dec_register_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes, state->reg_field);
		break;

	case I386DEC_S_MI:
		/* The immediate follows the ModRM bytes; it is signed. */
		state->operand_count = 2;
		i386dec_rm_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes);
		status = i386dec_immediate(state, immediate_size, 1, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		break;

	case I386DEC_S_MI8S:
		/* An 8-bit immediate sign-extended to the operation size is written as the extended value. */
		state->operand_count = 2;
		i386dec_rm_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes);
		status = i386dec_immediate(state, 1, 1, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		break;

	case I386DEC_S_ACC_I:
		/* The immediate goes to the accumulator of the operation size. */
		state->operand_count = 2;
		status = i386dec_immediate(state, immediate_size, 1, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		i386dec_register_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes, 0);
		break;

	case I386DEC_S_E:
		state->operand_count = 1;
		i386dec_rm_text(state, state->operand[0], I386DEC_OPERAND_SIZE, size_bytes);
		break;

	case I386DEC_S_E_INDIRECT:
		/* An indirect call or jump is written with a star before its operand. */
		state->operand_count = 1;
		state->operand[0][0] = '*';
		state->operand[0][1] = '\0';
		i386dec_rm_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes);
		i386dec_cat(state, state->operand[0], I386DEC_OPERAND_SIZE, state->operand[1]);
		break;

	case I386DEC_S_E_I8U:
		/* A shift count is an unsigned byte. */
		state->operand_count = 2;
		i386dec_rm_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes);
		status = i386dec_immediate(state, 1, 0, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		break;

	case I386DEC_S_E_ONE:
		/* The shift by one is written with its count. */
		state->operand_count = 2;
		state->operand[0][0] = '\0';
		i386dec_cat(state, state->operand[0], I386DEC_OPERAND_SIZE, "$1");
		i386dec_rm_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes);
		break;

	case I386DEC_S_E_CL:
		/* The shift by CL is written with the register. */
		state->operand_count = 2;
		state->operand[0][0] = '\0';
		i386dec_cat(state, state->operand[0], I386DEC_OPERAND_SIZE, "%cl");
		i386dec_rm_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes);
		break;

	case I386DEC_S_PLUS_R:
		state->operand_count = 1;
		i386dec_register_text(state, state->operand[0], I386DEC_OPERAND_SIZE, size_bytes, opcode & 7U);
		break;

	case I386DEC_S_XCHG_ACC:
		/* The register of the opcode is written first and the accumulator second, as the reg and r/m operands of the long form (87 /r) are, so that both forms read the same. */
		state->operand_count = 2;
		i386dec_register_text(state, state->operand[0], I386DEC_OPERAND_SIZE, size_bytes, opcode & 7U);
		i386dec_register_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes, 0);
		break;

	case I386DEC_S_MOFFS_LOAD:
		/* The absolute address is the source and the accumulator the destination. */
		state->operand_count = 2;
		status = i386dec_absolute(state, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		i386dec_register_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes, 0);
		break;

	case I386DEC_S_MOFFS_STORE:
		/* The accumulator is the source and the absolute address the destination. */
		state->operand_count = 2;
		i386dec_register_text(state, state->operand[0], I386DEC_OPERAND_SIZE, size_bytes, 0);
		status = i386dec_absolute(state, state->operand[1], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		break;

	case I386DEC_S_INT3:
		state->operand_count = 1;
		state->operand[0][0] = '\0';
		i386dec_cat(state, state->operand[0], I386DEC_OPERAND_SIZE, "$3");
		break;

	case I386DEC_S_MOV_B_IMM:
		state->operand_count = 2;
		status = i386dec_immediate(state, 1, 1, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		i386dec_register_text(state, state->operand[1], I386DEC_OPERAND_SIZE, 1, opcode & 7U);
		break;

	case I386DEC_S_MOV_V_IMM:
		state->operand_count = 2;
		status = i386dec_immediate(state, immediate_size, 1, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		i386dec_register_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes, opcode & 7U);
		break;

	case I386DEC_S_IMUL3:
		/* The immediate is the first operand, then the source, then the destination register. */
		state->operand_count = 3;
		i386dec_rm_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes);
		i386dec_register_text(state, state->operand[2], I386DEC_OPERAND_SIZE, size_bytes, state->reg_field);
		status = i386dec_immediate(state, immediate_size, 1, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		break;

	case I386DEC_S_IMUL3_I8:
		state->operand_count = 3;
		i386dec_rm_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes);
		i386dec_register_text(state, state->operand[2], I386DEC_OPERAND_SIZE, size_bytes, state->reg_field);
		status = i386dec_immediate(state, 1, 1, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		break;

	case I386DEC_S_REL8:
		state->operand_count = 1;
		status = i386dec_relative(state, 1, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		break;

	case I386DEC_S_REL32:
		state->operand_count = 1;
		status = i386dec_relative(state, 4, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		break;

	case I386DEC_S_INT:
		state->operand_count = 1;
		status = i386dec_immediate(state, 1, 0, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		break;

	case I386DEC_S_RET_I:
		state->operand_count = 1;
		status = i386dec_immediate(state, 2, 0, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		break;

	case I386DEC_S_PUSH_I32:
		state->operand_count = 1;
		status = i386dec_immediate(state, 4, 1, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		break;

	case I386DEC_S_PUSH_I8:
		state->operand_count = 1;
		status = i386dec_immediate(state, 1, 1, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		break;

	case I386DEC_S_SETCC:
		/* The reg field of setcc is not used and is zero in the encoding. */
		if (state->reg_field != 0)
			return -1;
		state->operand_count = 1;
		i386dec_rm_text(state, state->operand[0], I386DEC_OPERAND_SIZE, 1);
		break;

	case I386DEC_S_MOVX:
		/* The source is r/m of the source size and the destination a register of the operation size; a 16-bit source has no 16-bit form. */
		source_size = entry->source_size;
		if (source_size == 2 && size_bytes == 2)
			return -1;
		state->operand_count = 2;
		i386dec_rm_text(state, state->operand[0], I386DEC_OPERAND_SIZE, source_size);
		i386dec_register_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes, state->reg_field);
		break;

	case I386DEC_S_SHD_I:
		/* The count is an unsigned byte, then the register, then the destination. */
		state->operand_count = 3;
		i386dec_register_text(state, state->operand[1], I386DEC_OPERAND_SIZE, size_bytes, state->reg_field);
		i386dec_rm_text(state, state->operand[2], I386DEC_OPERAND_SIZE, size_bytes);
		status = i386dec_immediate(state, 1, 0, state->operand[0], I386DEC_OPERAND_SIZE);
		if (status != 0)
			return -1;
		break;

	default:
		return -1;
	}

	/* Succeeded: the operands are read. */
	return 0;
}

/*
 * Decodes the operands of one found entry and writes its name: 0, or -1 for an encoding the entry refuses.
 */
static int
i386dec_entry_decode(
	struct i386dec_state *state,
	const struct i386dec_entry *entry,
	unsigned opcode)
{
	unsigned size_bytes;
	int status;

	/* Chooses the operation size, refusing a 66 prefix where the size is fixed. */
	status = i386dec_operand_size(state, entry, &size_bytes);
	if (status != 0)
		return -1;

	/* Refuses a segment prefix on an instruction that does not address memory. */
	if (state->segment && (entry->flags & I386DEC_F_NO_SEGMENT) != 0)
		return -1;

	/* Refuses the register form of an instruction that needs memory. */
	if (i386dec_shape_has_modrm(entry->shape) && (entry->flags & I386DEC_F_MEM_ONLY) != 0 && state->mod == 3)
		return -1;

	/* Takes the lock prefix when the instruction accepts it. */
	if (i386dec_shape_has_modrm(entry->shape)) {
		status = i386dec_check_lock(state, entry);
		if (status != 0)
			return -1;
	}

	/* Reads the operands. */
	status = i386dec_operands(state, entry, opcode, size_bytes);
	if (status != 0)
		return -1;

	/* Writes the mnemonic. */
	i386dec_name(state, entry, opcode, size_bytes);

	/* Succeeded: the instruction is decoded. */
	return 0;
}

/*
 * Decodes an instruction of the one-byte opcode map: 0, or -1 for an encoding outside the subset.
 */
static int
i386dec_one_byte(
	struct i386dec_state *state,
	unsigned opcode)
{
	struct i386dec_entry synthesized;
	const struct i386dec_entry *entry;
	unsigned digit;
	int status;

	/* The ALU rows 00 to 3F: the name is the row, the form is the column; columns 6 and 7 are not in the subset. */
	if (opcode < 0x40) {
		if ((opcode & 7U) >= 6)
			return -1;
		synthesized = i386dec_alu_forms[opcode & 7U];
		synthesized.name = i386dec_alu_names[opcode >> 3];

		/* CMP only reads its destination, so it takes no lock. */
		if ((opcode >> 3) == 7)
			synthesized.flags &= (unsigned char)~I386DEC_F_LOCK;

		/* Reads the ModRM byte of the forms that have one. */
		if (i386dec_shape_has_modrm(synthesized.shape)) {
			status = i386dec_modrm(state);
			if (status != 0)
				return -1;
		}
		status = i386dec_entry_decode(state, &synthesized, opcode);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Group 1 (80, 81, 83): the /digit of the ModRM byte names the ALU operation. */
	if (opcode == 0x80 || opcode == 0x81 || opcode == 0x83) {
		status = i386dec_modrm(state);
		if (status != 0)
			return -1;
		digit = state->reg_field;
		if (opcode == 0x80) {
			synthesized = i386dec_group1_forms[0];
		} else if (opcode == 0x81) {
			synthesized = i386dec_group1_forms[1];
		} else {
			synthesized = i386dec_group1_forms[2];
		}
		synthesized.name = i386dec_alu_names[digit];
		if (digit == 7)
			synthesized.flags &= (unsigned char)~I386DEC_F_LOCK;
		status = i386dec_entry_decode(state, &synthesized, opcode);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Finds the row by the opcode byte alone first, to learn whether the opcode is a group that needs the /digit. */
	status = i386dec_find(i386dec_one_byte_map, sizeof(i386dec_one_byte_map) / sizeof(i386dec_one_byte_map[0]), opcode, I386DEC_ANY_DIGIT, &entry);
	if (status != 0) {
		/* A group row does not match an unknown digit: look for any row of the opcode. */
		entry = NULL;
	}

	/* Reads the ModRM byte of a group opcode and finds the row of its /digit. */
	if (entry == NULL) {
		status = i386dec_modrm(state);
		if (status != 0)
			return -1;
		status = i386dec_find(i386dec_one_byte_map, sizeof(i386dec_one_byte_map) / sizeof(i386dec_one_byte_map[0]), opcode, (int)state->reg_field, &entry);
		if (status != 0)
			return -1;
	} else if (i386dec_shape_has_modrm(entry->shape)) {
		status = i386dec_modrm(state);
		if (status != 0)
			return -1;
	}

	/* Decodes the operands of the row. */
	status = i386dec_entry_decode(state, entry, opcode);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is decoded. */
	return 0;
}

/*
 * Decodes an instruction of the two-byte opcode map (the first byte, 0F, is read): 0, or -1 for an encoding outside the subset.
 */
static int
i386dec_two_byte(
	struct i386dec_state *state)
{
	const struct i386dec_entry *entry;
	unsigned long byte;
	unsigned opcode;
	int status;

	/* Reads the second opcode byte. */
	status = i386dec_take(state, 1, &byte);
	if (status != 0)
		return -1;
	opcode = (unsigned)byte;

	/* Finds the row by the opcode byte alone first, as in the one-byte map. */
	status = i386dec_find(i386dec_two_byte_map, sizeof(i386dec_two_byte_map) / sizeof(i386dec_two_byte_map[0]), opcode, I386DEC_ANY_DIGIT, &entry);
	if (status != 0)
		entry = NULL;

	/* Reads the ModRM byte of a group opcode and finds the row of its /digit, or reads the ModRM byte of a row that has one. */
	if (entry == NULL) {
		status = i386dec_modrm(state);
		if (status != 0)
			return -1;
		status = i386dec_find(i386dec_two_byte_map, sizeof(i386dec_two_byte_map) / sizeof(i386dec_two_byte_map[0]), opcode, (int)state->reg_field, &entry);
		if (status != 0)
			return -1;
	} else if (i386dec_shape_has_modrm(entry->shape)) {
		status = i386dec_modrm(state);
		if (status != 0)
			return -1;
	}

	/* Decodes the operands of the row. */
	status = i386dec_entry_decode(state, entry, opcode);
	if (status != 0)
		return -1;

	/* Succeeded: the instruction is decoded. */
	return 0;
}

/*
 * Decodes an x87 instruction of an escape byte D8 to DF: 0, or -1 for an encoding outside the subset.
 *
 * The ModRM byte below C0 names memory (the nnn field selects the instruction), and C0 and above is a register form selected by the whole byte.  No x87 instruction takes the operand-size prefix or the lock prefix.
 */
static int
i386dec_x87(
	struct i386dec_state *state,
	unsigned escape)
{
	size_t index;
	size_t count;
	unsigned modrm;
	unsigned register_number;
	const struct i386dec_x87_register *row;
	char register_text[I386DEC_OPERAND_SIZE];
	int status;

	/* Refuses the prefixes no x87 instruction takes. */
	if (state->size_prefix)
		return -1;
	if (state->lock)
		return -1;

	/* Reads the ModRM byte. */
	status = i386dec_modrm(state);
	if (status != 0)
		return -1;

	/* A ModRM byte below C0 names memory: finds the row by the escape byte and the nnn field. */
	if (state->mod != 3) {
		count = sizeof(i386dec_x87_memory_map) / sizeof(i386dec_x87_memory_map[0]);
		for (index = 0;
		     index < count;
		     index++) {
			if (i386dec_x87_memory_map[index].escape != escape)
				continue;
			if (i386dec_x87_memory_map[index].digit != state->reg_field)
				continue;

			/* Writes the mnemonic and the memory operand. */
			state->name[0] = '\0';
			i386dec_cat(state, state->name, sizeof(state->name), i386dec_x87_memory_map[index].name);
			state->operand_count = 1;
			i386dec_rm_text(state, state->operand[0], I386DEC_OPERAND_SIZE, 4);
			return 0;
		}

		/* The escape and digit are not in the subset. */
		return -1;
	}

	/* A register form: finds the row whose run holds the whole ModRM byte. */
	modrm = 0xC0U | (state->reg_field << 3) | state->rm_field;
	count = sizeof(i386dec_x87_register_map) / sizeof(i386dec_x87_register_map[0]);
	row = NULL;
	for (index = 0;
	     index < count;
	     index++) {
		if (i386dec_x87_register_map[index].escape != escape)
			continue;
		if (modrm < i386dec_x87_register_map[index].modrm)
			continue;
		if (modrm >= (unsigned)i386dec_x87_register_map[index].modrm + i386dec_x87_register_map[index].span)
			continue;
		row = &i386dec_x87_register_map[index];
		break;
	}
	if (row == NULL)
		return -1;

	/* The stack register of a run of eight is the low three bits; %st is st(0), the others %st(i). */
	register_number = state->rm_field;
	register_text[0] = '\0';
	if (register_number == 0) {
		i386dec_cat(state, register_text, sizeof(register_text), "%st");
	} else {
		i386dec_cat(state, register_text, sizeof(register_text), "%st(");
		i386dec_cat_unsigned(state, register_text, sizeof(register_text), register_number);
		i386dec_cat(state, register_text, sizeof(register_text), ")");
	}

	/* Writes the mnemonic and the operands in the AT&T order the shape gives. */
	state->name[0] = '\0';
	i386dec_cat(state, state->name, sizeof(state->name), row->name);
	state->operand_count = 0;
	if (row->shape == I386DEC_X_ST_I) {
		state->operand_count = 1;
		i386dec_cat(state, state->operand[0], I386DEC_OPERAND_SIZE, register_text);
	} else if (row->shape == I386DEC_X_STI_ST) {
		state->operand_count = 2;
		i386dec_cat(state, state->operand[0], I386DEC_OPERAND_SIZE, register_text);
		i386dec_cat(state, state->operand[1], I386DEC_OPERAND_SIZE, "%st");
	} else if (row->shape == I386DEC_X_ST_STI) {
		state->operand_count = 2;
		i386dec_cat(state, state->operand[0], I386DEC_OPERAND_SIZE, "%st");
		i386dec_cat(state, state->operand[1], I386DEC_OPERAND_SIZE, register_text);
	} else if (row->shape == I386DEC_X_AX) {
		state->operand_count = 1;
		i386dec_cat(state, state->operand[0], I386DEC_OPERAND_SIZE, "%ax");
	}

	/* Succeeded: the instruction is decoded. */
	return 0;
}

/*
 * Writes the text of the decoded instruction into the caller's buffer: 0, or -1 when it does not fit text_size.
 */
static int
i386dec_compose(
	const struct i386dec_state *state,
	char *text,
	size_t text_size)
{
	char line[I386DEC_NAME_SIZE + 8 + I386DEC_OPERAND_MAX * (I386DEC_OPERAND_SIZE + 2) + 1];
	size_t used;
	unsigned index;

	/* Starts the line with the lock prefix when the instruction has one, then the mnemonic. */
	line[0] = '\0';
	if (state->lock_taken)
		strcpy(line, "lock ");
	strcat(line, state->name);

	/* Appends a tab and the operands separated by a comma and a space. */
	for (index = 0;
	     index < state->operand_count;
	     index++) {
		if (index == 0) {
			strcat(line, "\t");
		} else {
			strcat(line, ", ");
		}
		strcat(line, state->operand[index]);
	}

	/* Refuses a text that does not fit the caller's buffer with its end. */
	used = strlen(line);
	if (used + 1 > text_size)
		return -1;

	/* Copies the line with its end. */
	memcpy(text, line, used + 1);

	/* Succeeded: the text is written. */
	return 0;
}
