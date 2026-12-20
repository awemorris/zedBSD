/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The opcode tables of the x86_64 instruction decoder of the zedBSD objdump
 * command, as dis-x86_64.c reads them.
 *
 * A row says what one opcode (or one row of a group) is called and which
 * operands it takes.  The operands are listed in the order of the Intel
 * manual (destination first) and written in the AT&T order (source first).
 * The names of the operand kinds follow the abbreviations of the opcode map
 * of the Intel manual.
 */

#ifndef USERLAND_BASE_OBJDUMP_DIS_X86_64_H
#define USERLAND_BASE_OBJDUMP_DIS_X86_64_H

#include <stddef.h>

/* The opcode is followed by a ModRM byte. */
#define DIS_X64_MODRM		0x0001

/* The reg field of the ModRM byte chooses a row of the group the row names. */
#define DIS_X64_GROUP		0x0002

/* The mnemonic takes a size suffix: b for a byte operation, otherwise w, l or q from the operand size. */
#define DIS_X64_SUFFIX		0x0004

/* The operation works on bytes, so its suffix is b. */
#define DIS_X64_BYTE		0x0008

/* The operation is 64 bits wide with no prefix: its suffix is q and an operand-size prefix is refused. */
#define DIS_X64_FIXED_Q		0x0010

/* The ModRM operand is the target of an indirect branch and is written after a star. */
#define DIS_X64_INDIRECT	0x0020

/* The mnemonic holds three names, for operand sizes 16, 32 and 64 bits, separated by slashes. */
#define DIS_X64_NAMES3		0x0040

/* The instruction is a string instruction: a repeat prefix belongs to it. */
#define DIS_X64_STRING		0x0080

/* The repeat prefix of the string instruction is called repe (cmps and scas) rather than rep. */
#define DIS_X64_REPE		0x0100

/* The row is the one chosen by a mandatory F3 prefix. */
#define DIS_X64_NEED_F3		0x0200

/* The instruction needs REX.W (movslq). */
#define DIS_X64_NEED_W		0x0400

/* The operands are written in the order the manual lists them (enter). */
#define DIS_X64_KEEP_ORDER	0x0800

/* The instruction has no 16-bit form (bswap). */
#define DIS_X64_NO_16		0x1000

/* The row is the nop that is a short form of xchg with the accumulator. */
#define DIS_X64_NOP_ALIAS	0x2000

/* The instruction may take a LOCK prefix, which needs a memory operand it writes. */
#define DIS_X64_LOCKABLE	0x4000

/* The row is not the one chosen when a REX prefix is present (pause is not 90 with REX.B). */
#define DIS_X64_NO_REX		0x8000

/*
 * The kinds of operand a row names.
 */
enum dis_x86_64_operand {
	DIS_X64_OP_NONE,
	DIS_X64_OP_Eb,		/* byte register or memory */
	DIS_X64_OP_Ev,		/* register or memory of the operand size */
	DIS_X64_OP_Ew,		/* 16-bit register or memory */
	DIS_X64_OP_Ed,		/* 32-bit register or memory */
	DIS_X64_OP_Eq,		/* 64-bit register or memory */
	DIS_X64_OP_Gb,		/* byte register of the ModRM reg field */
	DIS_X64_OP_Gv,		/* register of the operand size of the reg field */
	DIS_X64_OP_Ib,		/* 8-bit immediate */
	DIS_X64_OP_Ibs,		/* 8-bit immediate extended with its sign */
	DIS_X64_OP_Iw,		/* 16-bit immediate */
	DIS_X64_OP_Iz,		/* 16-bit (operand size 16) or 32-bit immediate, extended with its sign for operand size 64 */
	DIS_X64_OP_Ids,		/* 32-bit immediate extended with its sign */
	DIS_X64_OP_Iv,		/* immediate of the operand size, 64 bits for operand size 64 */
	DIS_X64_OP_Jb,		/* 8-bit displacement of a branch */
	DIS_X64_OP_Jz,		/* 32-bit displacement of a branch */
	DIS_X64_OP_M,		/* memory only */
	DIS_X64_OP_Zb,		/* byte register in the low bits of the opcode */
	DIS_X64_OP_Zv,		/* register of the operand size in the low bits of the opcode */
	DIS_X64_OP_Zq,		/* 64-bit register in the low bits of the opcode */
	DIS_X64_OP_AL,
	DIS_X64_OP_rAX,		/* the accumulator of the operand size */
	DIS_X64_OP_CL,
	DIS_X64_OP_ONE,		/* the constant 1 of a shift */
	DIS_X64_OP_Ob,		/* byte at an absolute address (moffs) */
	DIS_X64_OP_Ov,		/* operand size at an absolute address (moffs) */
	DIS_X64_OP_Xb,		/* byte at ds:rsi */
	DIS_X64_OP_Xv,		/* operand size at ds:rsi */
	DIS_X64_OP_Yb,		/* byte at es:rdi */
	DIS_X64_OP_Yv,		/* operand size at es:rdi */
	DIS_X64_OP_FS,
	DIS_X64_OP_GS
};

/*
 * The groups of rows that share an opcode and are told apart by the reg field.
 */
enum dis_x86_64_group {
	DIS_X64_GROUP_NONE,
	DIS_X64_GROUP_1,	/* 80, 81, 83: add or adc sbb and sub xor cmp */
	DIS_X64_GROUP_2,	/* C0, C1, D0 to D3: shifts and rotates */
	DIS_X64_GROUP_3B,	/* F6: test, not, neg, mul, imul, div, idiv on bytes */
	DIS_X64_GROUP_3V,	/* F7: the same on the operand size */
	DIS_X64_GROUP_4,	/* FE: inc and dec of a byte */
	DIS_X64_GROUP_5,	/* FF: inc, dec, call, jmp, push */
	DIS_X64_GROUP_1A,	/* 8F: pop */
	DIS_X64_GROUP_11,	/* C6, C7: mov of an immediate */
	DIS_X64_GROUP_8,	/* 0F BA: bt, bts, btr, btc of an immediate bit */
	DIS_X64_GROUP_COUNT
};

/*
 * One row of an opcode table: what the opcode (or the reg value of a group) is
 * and the operands it takes.  A row of a group with no first operand takes the
 * operands of the row that names the group.
 */
struct dis_x86_64_opcode {
	unsigned char opcode;		/* the opcode byte, or the reg field value in a group */
	unsigned short flags;		/* DIS_X64_* */
	const char *mnemonic;		/* the name without the size suffix; NULL for a reg value no instruction has */
	unsigned char operands[3];	/* DIS_X64_OP_*, in the order of the manual */
	unsigned char group;		/* DIS_X64_GROUP_* when the row names a group */
};

/* The rows of the one-byte opcode map (Table A-2) that are instructions, and how many. */
extern const struct dis_x86_64_opcode dis_x86_64_one_byte[];
extern const size_t dis_x86_64_one_byte_count;

/* The rows of the two-byte opcode map (0F xx, Table A-3), and how many. */
extern const struct dis_x86_64_opcode dis_x86_64_two_byte[];
extern const size_t dis_x86_64_two_byte_count;

/* The rows of each group, eight for each value of the reg field, indexed by the group. */
extern const struct dis_x86_64_opcode dis_x86_64_groups[DIS_X64_GROUP_COUNT][8];

#endif
