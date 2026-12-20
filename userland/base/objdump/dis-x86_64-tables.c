/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The opcode tables of the x86_64 instruction decoder of the zedBSD objdump
 * command: the one-byte map, the 0F map and the groups.  The decoder is in
 * dis-x86_64.c.
 */

#include "userland/base/objdump/dis-x86_64.h"

/*
 * The rows of the one-byte opcode map, in the order of the opcodes.
 *
 * Values referenced: [SDM2] Appendix A, Table A-2 (One-byte Opcode Map) and Section A.4 for the groups they name.
 */
const struct dis_x86_64_opcode dis_x86_64_one_byte[] = {
	/*
	 * The arithmetic and logic instructions 00 to 3F (add, or, adc, sbb, and, sub, xor, cmp).
	 */
	{ 0x00, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "add", { DIS_X64_OP_Eb, DIS_X64_OP_Gb, DIS_X64_OP_NONE }, 0 },
	{ 0x01, DIS_X64_MODRM | DIS_X64_SUFFIX, "add", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0x02, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "add", { DIS_X64_OP_Gb, DIS_X64_OP_Eb, DIS_X64_OP_NONE }, 0 },
	{ 0x03, DIS_X64_MODRM | DIS_X64_SUFFIX, "add", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x04, DIS_X64_SUFFIX | DIS_X64_BYTE, "add", { DIS_X64_OP_AL, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0x05, DIS_X64_SUFFIX, "add", { DIS_X64_OP_rAX, DIS_X64_OP_Iz, DIS_X64_OP_NONE }, 0 },
	{ 0x08, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "or", { DIS_X64_OP_Eb, DIS_X64_OP_Gb, DIS_X64_OP_NONE }, 0 },
	{ 0x09, DIS_X64_MODRM | DIS_X64_SUFFIX, "or", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0x0A, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "or", { DIS_X64_OP_Gb, DIS_X64_OP_Eb, DIS_X64_OP_NONE }, 0 },
	{ 0x0B, DIS_X64_MODRM | DIS_X64_SUFFIX, "or", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x0C, DIS_X64_SUFFIX | DIS_X64_BYTE, "or", { DIS_X64_OP_AL, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0x0D, DIS_X64_SUFFIX, "or", { DIS_X64_OP_rAX, DIS_X64_OP_Iz, DIS_X64_OP_NONE }, 0 },
	{ 0x10, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "adc", { DIS_X64_OP_Eb, DIS_X64_OP_Gb, DIS_X64_OP_NONE }, 0 },
	{ 0x11, DIS_X64_MODRM | DIS_X64_SUFFIX, "adc", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0x12, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "adc", { DIS_X64_OP_Gb, DIS_X64_OP_Eb, DIS_X64_OP_NONE }, 0 },
	{ 0x13, DIS_X64_MODRM | DIS_X64_SUFFIX, "adc", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x14, DIS_X64_SUFFIX | DIS_X64_BYTE, "adc", { DIS_X64_OP_AL, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0x15, DIS_X64_SUFFIX, "adc", { DIS_X64_OP_rAX, DIS_X64_OP_Iz, DIS_X64_OP_NONE }, 0 },
	{ 0x18, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "sbb", { DIS_X64_OP_Eb, DIS_X64_OP_Gb, DIS_X64_OP_NONE }, 0 },
	{ 0x19, DIS_X64_MODRM | DIS_X64_SUFFIX, "sbb", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0x1A, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "sbb", { DIS_X64_OP_Gb, DIS_X64_OP_Eb, DIS_X64_OP_NONE }, 0 },
	{ 0x1B, DIS_X64_MODRM | DIS_X64_SUFFIX, "sbb", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x1C, DIS_X64_SUFFIX | DIS_X64_BYTE, "sbb", { DIS_X64_OP_AL, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0x1D, DIS_X64_SUFFIX, "sbb", { DIS_X64_OP_rAX, DIS_X64_OP_Iz, DIS_X64_OP_NONE }, 0 },
	{ 0x20, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "and", { DIS_X64_OP_Eb, DIS_X64_OP_Gb, DIS_X64_OP_NONE }, 0 },
	{ 0x21, DIS_X64_MODRM | DIS_X64_SUFFIX, "and", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0x22, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "and", { DIS_X64_OP_Gb, DIS_X64_OP_Eb, DIS_X64_OP_NONE }, 0 },
	{ 0x23, DIS_X64_MODRM | DIS_X64_SUFFIX, "and", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x24, DIS_X64_SUFFIX | DIS_X64_BYTE, "and", { DIS_X64_OP_AL, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0x25, DIS_X64_SUFFIX, "and", { DIS_X64_OP_rAX, DIS_X64_OP_Iz, DIS_X64_OP_NONE }, 0 },
	{ 0x28, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "sub", { DIS_X64_OP_Eb, DIS_X64_OP_Gb, DIS_X64_OP_NONE }, 0 },
	{ 0x29, DIS_X64_MODRM | DIS_X64_SUFFIX, "sub", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0x2A, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "sub", { DIS_X64_OP_Gb, DIS_X64_OP_Eb, DIS_X64_OP_NONE }, 0 },
	{ 0x2B, DIS_X64_MODRM | DIS_X64_SUFFIX, "sub", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x2C, DIS_X64_SUFFIX | DIS_X64_BYTE, "sub", { DIS_X64_OP_AL, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0x2D, DIS_X64_SUFFIX, "sub", { DIS_X64_OP_rAX, DIS_X64_OP_Iz, DIS_X64_OP_NONE }, 0 },
	{ 0x30, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "xor", { DIS_X64_OP_Eb, DIS_X64_OP_Gb, DIS_X64_OP_NONE }, 0 },
	{ 0x31, DIS_X64_MODRM | DIS_X64_SUFFIX, "xor", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0x32, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "xor", { DIS_X64_OP_Gb, DIS_X64_OP_Eb, DIS_X64_OP_NONE }, 0 },
	{ 0x33, DIS_X64_MODRM | DIS_X64_SUFFIX, "xor", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x34, DIS_X64_SUFFIX | DIS_X64_BYTE, "xor", { DIS_X64_OP_AL, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0x35, DIS_X64_SUFFIX, "xor", { DIS_X64_OP_rAX, DIS_X64_OP_Iz, DIS_X64_OP_NONE }, 0 },
	{ 0x38, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "cmp", { DIS_X64_OP_Eb, DIS_X64_OP_Gb, DIS_X64_OP_NONE }, 0 },
	{ 0x39, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmp", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0x3A, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "cmp", { DIS_X64_OP_Gb, DIS_X64_OP_Eb, DIS_X64_OP_NONE }, 0 },
	{ 0x3B, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmp", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x3C, DIS_X64_SUFFIX | DIS_X64_BYTE, "cmp", { DIS_X64_OP_AL, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0x3D, DIS_X64_SUFFIX, "cmp", { DIS_X64_OP_rAX, DIS_X64_OP_Iz, DIS_X64_OP_NONE }, 0 },

	/*
	 * push and pop of a register (50 to 5F), movslq (63), push of an immediate (68, 6A) and imul of an immediate (69, 6B).
	 */
	{ 0x50, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "push", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x51, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "push", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x52, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "push", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x53, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "push", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x54, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "push", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x55, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "push", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x56, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "push", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x57, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "push", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x58, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "pop", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x59, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "pop", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x5A, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "pop", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x5B, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "pop", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x5C, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "pop", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x5D, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "pop", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x5E, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "pop", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x5F, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "pop", { DIS_X64_OP_Zq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x63, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_NEED_W, "movsl", { DIS_X64_OP_Gv, DIS_X64_OP_Ed, DIS_X64_OP_NONE }, 0 },
	{ 0x68, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "push", { DIS_X64_OP_Ids, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x69, DIS_X64_MODRM | DIS_X64_SUFFIX, "imul", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_Iz }, 0 },
	{ 0x6A, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "push", { DIS_X64_OP_Ibs, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x6B, DIS_X64_MODRM | DIS_X64_SUFFIX, "imul", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_Ibs }, 0 },

	/*
	 * The conditional jumps with an 8-bit displacement (70 to 7F).
	 */
	{ 0x70, 0, "jo", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x71, 0, "jno", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x72, 0, "jb", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x73, 0, "jae", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x74, 0, "je", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x75, 0, "jne", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x76, 0, "jbe", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x77, 0, "ja", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x78, 0, "js", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x79, 0, "jns", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x7A, 0, "jp", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x7B, 0, "jnp", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x7C, 0, "jl", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x7D, 0, "jge", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x7E, 0, "jle", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x7F, 0, "jg", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },

	/*
	 * The immediate group 1 (80, 81, 83), test, xchg, mov, lea and the pop group (8F).
	 */
	{ 0x80, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX | DIS_X64_BYTE, NULL, { DIS_X64_OP_Eb, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, DIS_X64_GROUP_1 },
	{ 0x81, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX, NULL, { DIS_X64_OP_Ev, DIS_X64_OP_Iz, DIS_X64_OP_NONE }, DIS_X64_GROUP_1 },
	{ 0x83, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX, NULL, { DIS_X64_OP_Ev, DIS_X64_OP_Ibs, DIS_X64_OP_NONE }, DIS_X64_GROUP_1 },
	{ 0x84, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "test", { DIS_X64_OP_Eb, DIS_X64_OP_Gb, DIS_X64_OP_NONE }, 0 },
	{ 0x85, DIS_X64_MODRM | DIS_X64_SUFFIX, "test", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0x86, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "xchg", { DIS_X64_OP_Eb, DIS_X64_OP_Gb, DIS_X64_OP_NONE }, 0 },
	{ 0x87, DIS_X64_MODRM | DIS_X64_SUFFIX, "xchg", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0x88, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "mov", { DIS_X64_OP_Eb, DIS_X64_OP_Gb, DIS_X64_OP_NONE }, 0 },
	{ 0x89, DIS_X64_MODRM | DIS_X64_SUFFIX, "mov", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0x8A, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "mov", { DIS_X64_OP_Gb, DIS_X64_OP_Eb, DIS_X64_OP_NONE }, 0 },
	{ 0x8B, DIS_X64_MODRM | DIS_X64_SUFFIX, "mov", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x8D, DIS_X64_MODRM | DIS_X64_SUFFIX, "lea", { DIS_X64_OP_Gv, DIS_X64_OP_M, DIS_X64_OP_NONE }, 0 },
	{ 0x8F, DIS_X64_MODRM | DIS_X64_GROUP, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, DIS_X64_GROUP_1A },

	/*
	 * nop, pause and xchg with the accumulator (90 to 97), the sign extensions of the accumulator (98, 99) and the flag moves (9C to 9F).
	 */
	{ 0x90, DIS_X64_NEED_F3, "pause", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x90, DIS_X64_SUFFIX | DIS_X64_NOP_ALIAS, "xchg", { DIS_X64_OP_Zv, DIS_X64_OP_rAX, DIS_X64_OP_NONE }, 0 },
	{ 0x91, DIS_X64_SUFFIX, "xchg", { DIS_X64_OP_Zv, DIS_X64_OP_rAX, DIS_X64_OP_NONE }, 0 },
	{ 0x92, DIS_X64_SUFFIX, "xchg", { DIS_X64_OP_Zv, DIS_X64_OP_rAX, DIS_X64_OP_NONE }, 0 },
	{ 0x93, DIS_X64_SUFFIX, "xchg", { DIS_X64_OP_Zv, DIS_X64_OP_rAX, DIS_X64_OP_NONE }, 0 },
	{ 0x94, DIS_X64_SUFFIX, "xchg", { DIS_X64_OP_Zv, DIS_X64_OP_rAX, DIS_X64_OP_NONE }, 0 },
	{ 0x95, DIS_X64_SUFFIX, "xchg", { DIS_X64_OP_Zv, DIS_X64_OP_rAX, DIS_X64_OP_NONE }, 0 },
	{ 0x96, DIS_X64_SUFFIX, "xchg", { DIS_X64_OP_Zv, DIS_X64_OP_rAX, DIS_X64_OP_NONE }, 0 },
	{ 0x97, DIS_X64_SUFFIX, "xchg", { DIS_X64_OP_Zv, DIS_X64_OP_rAX, DIS_X64_OP_NONE }, 0 },
	{ 0x98, DIS_X64_NAMES3, "cbtw/cwtl/cltq", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x99, DIS_X64_NAMES3, "cwtd/cltd/cqto", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x9C, 0, "pushfq", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x9D, 0, "popfq", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x9E, 0, "sahf", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x9F, 0, "lahf", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },

	/*
	 * mov of the accumulator to and from an absolute address (A0 to A3) and the string instructions (A4 to AF).
	 */
	{ 0xA0, DIS_X64_SUFFIX | DIS_X64_BYTE, "movabs", { DIS_X64_OP_AL, DIS_X64_OP_Ob, DIS_X64_OP_NONE }, 0 },
	{ 0xA1, DIS_X64_SUFFIX, "movabs", { DIS_X64_OP_rAX, DIS_X64_OP_Ov, DIS_X64_OP_NONE }, 0 },
	{ 0xA2, DIS_X64_SUFFIX | DIS_X64_BYTE, "movabs", { DIS_X64_OP_Ob, DIS_X64_OP_AL, DIS_X64_OP_NONE }, 0 },
	{ 0xA3, DIS_X64_SUFFIX, "movabs", { DIS_X64_OP_Ov, DIS_X64_OP_rAX, DIS_X64_OP_NONE }, 0 },
	{ 0xA4, DIS_X64_STRING | DIS_X64_SUFFIX | DIS_X64_BYTE, "movs", { DIS_X64_OP_Yb, DIS_X64_OP_Xb, DIS_X64_OP_NONE }, 0 },
	{ 0xA5, DIS_X64_STRING | DIS_X64_SUFFIX, "movs", { DIS_X64_OP_Yv, DIS_X64_OP_Xv, DIS_X64_OP_NONE }, 0 },
	{ 0xA6, DIS_X64_STRING | DIS_X64_REPE | DIS_X64_SUFFIX | DIS_X64_BYTE, "cmps", { DIS_X64_OP_Xb, DIS_X64_OP_Yb, DIS_X64_OP_NONE }, 0 },
	{ 0xA7, DIS_X64_STRING | DIS_X64_REPE | DIS_X64_SUFFIX, "cmps", { DIS_X64_OP_Xv, DIS_X64_OP_Yv, DIS_X64_OP_NONE }, 0 },
	{ 0xA8, DIS_X64_SUFFIX | DIS_X64_BYTE, "test", { DIS_X64_OP_AL, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0xA9, DIS_X64_SUFFIX, "test", { DIS_X64_OP_rAX, DIS_X64_OP_Iz, DIS_X64_OP_NONE }, 0 },
	{ 0xAA, DIS_X64_STRING | DIS_X64_SUFFIX | DIS_X64_BYTE, "stos", { DIS_X64_OP_Yb, DIS_X64_OP_AL, DIS_X64_OP_NONE }, 0 },
	{ 0xAB, DIS_X64_STRING | DIS_X64_SUFFIX, "stos", { DIS_X64_OP_Yv, DIS_X64_OP_rAX, DIS_X64_OP_NONE }, 0 },
	{ 0xAC, DIS_X64_STRING | DIS_X64_SUFFIX | DIS_X64_BYTE, "lods", { DIS_X64_OP_AL, DIS_X64_OP_Xb, DIS_X64_OP_NONE }, 0 },
	{ 0xAD, DIS_X64_STRING | DIS_X64_SUFFIX, "lods", { DIS_X64_OP_rAX, DIS_X64_OP_Xv, DIS_X64_OP_NONE }, 0 },
	{ 0xAE, DIS_X64_STRING | DIS_X64_REPE | DIS_X64_SUFFIX | DIS_X64_BYTE, "scas", { DIS_X64_OP_AL, DIS_X64_OP_Yb, DIS_X64_OP_NONE }, 0 },
	{ 0xAF, DIS_X64_STRING | DIS_X64_REPE | DIS_X64_SUFFIX, "scas", { DIS_X64_OP_rAX, DIS_X64_OP_Yv, DIS_X64_OP_NONE }, 0 },

	/*
	 * mov of an immediate to a register (B0 to BF).
	 */
	{ 0xB0, DIS_X64_SUFFIX | DIS_X64_BYTE, "mov", { DIS_X64_OP_Zb, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0xB1, DIS_X64_SUFFIX | DIS_X64_BYTE, "mov", { DIS_X64_OP_Zb, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0xB2, DIS_X64_SUFFIX | DIS_X64_BYTE, "mov", { DIS_X64_OP_Zb, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0xB3, DIS_X64_SUFFIX | DIS_X64_BYTE, "mov", { DIS_X64_OP_Zb, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0xB4, DIS_X64_SUFFIX | DIS_X64_BYTE, "mov", { DIS_X64_OP_Zb, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0xB5, DIS_X64_SUFFIX | DIS_X64_BYTE, "mov", { DIS_X64_OP_Zb, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0xB6, DIS_X64_SUFFIX | DIS_X64_BYTE, "mov", { DIS_X64_OP_Zb, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0xB7, DIS_X64_SUFFIX | DIS_X64_BYTE, "mov", { DIS_X64_OP_Zb, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0xB8, DIS_X64_NAMES3, "movw/movl/movabsq", { DIS_X64_OP_Zv, DIS_X64_OP_Iv, DIS_X64_OP_NONE }, 0 },
	{ 0xB9, DIS_X64_NAMES3, "movw/movl/movabsq", { DIS_X64_OP_Zv, DIS_X64_OP_Iv, DIS_X64_OP_NONE }, 0 },
	{ 0xBA, DIS_X64_NAMES3, "movw/movl/movabsq", { DIS_X64_OP_Zv, DIS_X64_OP_Iv, DIS_X64_OP_NONE }, 0 },
	{ 0xBB, DIS_X64_NAMES3, "movw/movl/movabsq", { DIS_X64_OP_Zv, DIS_X64_OP_Iv, DIS_X64_OP_NONE }, 0 },
	{ 0xBC, DIS_X64_NAMES3, "movw/movl/movabsq", { DIS_X64_OP_Zv, DIS_X64_OP_Iv, DIS_X64_OP_NONE }, 0 },
	{ 0xBD, DIS_X64_NAMES3, "movw/movl/movabsq", { DIS_X64_OP_Zv, DIS_X64_OP_Iv, DIS_X64_OP_NONE }, 0 },
	{ 0xBE, DIS_X64_NAMES3, "movw/movl/movabsq", { DIS_X64_OP_Zv, DIS_X64_OP_Iv, DIS_X64_OP_NONE }, 0 },
	{ 0xBF, DIS_X64_NAMES3, "movw/movl/movabsq", { DIS_X64_OP_Zv, DIS_X64_OP_Iv, DIS_X64_OP_NONE }, 0 },

	/*
	 * The shift groups (C0, C1, D0 to D3), ret (C2, C3), the mov group (C6, C7), enter, leave and int (C8, C9, CC, CD).
	 */
	{ 0xC0, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX | DIS_X64_BYTE, NULL, { DIS_X64_OP_Eb, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, DIS_X64_GROUP_2 },
	{ 0xC1, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX, NULL, { DIS_X64_OP_Ev, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, DIS_X64_GROUP_2 },
	{ 0xC2, 0, "ret", { DIS_X64_OP_Iw, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xC3, 0, "ret", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xC6, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX | DIS_X64_BYTE, NULL, { DIS_X64_OP_Eb, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, DIS_X64_GROUP_11 },
	{ 0xC7, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX, NULL, { DIS_X64_OP_Ev, DIS_X64_OP_Iz, DIS_X64_OP_NONE }, DIS_X64_GROUP_11 },
	{ 0xC8, DIS_X64_KEEP_ORDER, "enter", { DIS_X64_OP_Iw, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
	{ 0xC9, 0, "leave", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xCC, 0, "int3", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xCD, 0, "int", { DIS_X64_OP_Ib, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xD0, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX | DIS_X64_BYTE, NULL, { DIS_X64_OP_Eb, DIS_X64_OP_ONE, DIS_X64_OP_NONE }, DIS_X64_GROUP_2 },
	{ 0xD1, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX, NULL, { DIS_X64_OP_Ev, DIS_X64_OP_ONE, DIS_X64_OP_NONE }, DIS_X64_GROUP_2 },
	{ 0xD2, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX | DIS_X64_BYTE, NULL, { DIS_X64_OP_Eb, DIS_X64_OP_CL, DIS_X64_OP_NONE }, DIS_X64_GROUP_2 },
	{ 0xD3, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX, NULL, { DIS_X64_OP_Ev, DIS_X64_OP_CL, DIS_X64_OP_NONE }, DIS_X64_GROUP_2 },

	/*
	 * The loops and branches (E0 to E3, E8, E9, EB), hlt, cmc, group 3 (F6, F7), the flag instructions (F8 to FD) and groups 4 and 5 (FE, FF).
	 */
	{ 0xE0, 0, "loopne", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xE1, 0, "loope", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xE2, 0, "loop", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xE3, 0, "jrcxz", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xE8, 0, "call", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xE9, 0, "jmp", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xEB, 0, "jmp", { DIS_X64_OP_Jb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xF4, 0, "hlt", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xF5, 0, "cmc", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xF6, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX | DIS_X64_BYTE, NULL, { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, DIS_X64_GROUP_3B },
	{ 0xF7, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX, NULL, { DIS_X64_OP_Ev, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, DIS_X64_GROUP_3V },
	{ 0xF8, 0, "clc", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xF9, 0, "stc", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xFA, 0, "cli", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xFB, 0, "sti", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xFC, 0, "cld", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xFD, 0, "std", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xFE, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX | DIS_X64_BYTE, NULL, { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, DIS_X64_GROUP_4 },
	{ 0xFF, DIS_X64_MODRM | DIS_X64_GROUP, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, DIS_X64_GROUP_5 },
};

/* How many rows the table has. */
const size_t dis_x86_64_one_byte_count = sizeof(dis_x86_64_one_byte) / sizeof(dis_x86_64_one_byte[0]);

/*
 * The rows of the two-byte opcode map (the opcodes that follow 0F).
 *
 * Values referenced: [SDM2] Appendix A, Table A-3 (Two-byte Opcode Map) and Table A-6 for group 8.
 */
const struct dis_x86_64_opcode dis_x86_64_two_byte[] = {
	/*
	 * syscall, ud2, the multi-byte nop, rdtsc and cpuid.
	 */
	{ 0x05, 0, "syscall", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x0B, 0, "ud2", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x1F, DIS_X64_MODRM | DIS_X64_SUFFIX, "nop", { DIS_X64_OP_Ev, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x31, 0, "rdtsc", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xA2, 0, "cpuid", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },

	/*
	 * The conditional moves (0F 40 to 0F 4F).
	 */
	{ 0x40, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovo", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x41, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovno", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x42, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovb", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x43, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovae", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x44, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmove", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x45, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovne", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x46, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovbe", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x47, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmova", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x48, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovs", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x49, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovns", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x4A, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovp", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x4B, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovnp", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x4C, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovl", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x4D, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovge", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x4E, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovle", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0x4F, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmovg", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },

	/*
	 * The conditional jumps with a 32-bit displacement (0F 80 to 0F 8F).
	 */
	{ 0x80, 0, "jo", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x81, 0, "jno", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x82, 0, "jb", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x83, 0, "jae", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x84, 0, "je", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x85, 0, "jne", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x86, 0, "jbe", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x87, 0, "ja", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x88, 0, "js", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x89, 0, "jns", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x8A, 0, "jp", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x8B, 0, "jnp", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x8C, 0, "jl", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x8D, 0, "jge", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x8E, 0, "jle", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x8F, 0, "jg", { DIS_X64_OP_Jz, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },

	/*
	 * The byte sets on a condition (0F 90 to 0F 9F).
	 */
	{ 0x90, DIS_X64_MODRM, "seto", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x91, DIS_X64_MODRM, "setno", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x92, DIS_X64_MODRM, "setb", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x93, DIS_X64_MODRM, "setae", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x94, DIS_X64_MODRM, "sete", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x95, DIS_X64_MODRM, "setne", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x96, DIS_X64_MODRM, "setbe", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x97, DIS_X64_MODRM, "seta", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x98, DIS_X64_MODRM, "sets", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x99, DIS_X64_MODRM, "setns", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x9A, DIS_X64_MODRM, "setp", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x9B, DIS_X64_MODRM, "setnp", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x9C, DIS_X64_MODRM, "setl", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x9D, DIS_X64_MODRM, "setge", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x9E, DIS_X64_MODRM, "setle", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0x9F, DIS_X64_MODRM, "setg", { DIS_X64_OP_Eb, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },

	/*
	 * push and pop of fs and gs, the bit tests, shld and shrd, imul, cmpxchg, movzx, movsx, popcnt, tzcnt, lzcnt, bsf, bsr and xadd.
	 */
	{ 0xA0, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "push", { DIS_X64_OP_FS, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xA1, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "pop", { DIS_X64_OP_FS, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xA8, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "push", { DIS_X64_OP_GS, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xA9, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "pop", { DIS_X64_OP_GS, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xA3, DIS_X64_MODRM | DIS_X64_SUFFIX, "bt", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0xA4, DIS_X64_MODRM | DIS_X64_SUFFIX, "shld", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_Ib }, 0 },
	{ 0xA5, DIS_X64_MODRM | DIS_X64_SUFFIX, "shld", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_CL }, 0 },
	{ 0xAB, DIS_X64_MODRM | DIS_X64_SUFFIX, "bts", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0xAC, DIS_X64_MODRM | DIS_X64_SUFFIX, "shrd", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_Ib }, 0 },
	{ 0xAD, DIS_X64_MODRM | DIS_X64_SUFFIX, "shrd", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_CL }, 0 },
	{ 0xAF, DIS_X64_MODRM | DIS_X64_SUFFIX, "imul", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0xB0, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "cmpxchg", { DIS_X64_OP_Eb, DIS_X64_OP_Gb, DIS_X64_OP_NONE }, 0 },
	{ 0xB1, DIS_X64_MODRM | DIS_X64_SUFFIX, "cmpxchg", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0xB3, DIS_X64_MODRM | DIS_X64_SUFFIX, "btr", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0xB6, DIS_X64_MODRM | DIS_X64_SUFFIX, "movzb", { DIS_X64_OP_Gv, DIS_X64_OP_Eb, DIS_X64_OP_NONE }, 0 },
	{ 0xB7, DIS_X64_MODRM | DIS_X64_SUFFIX, "movzw", { DIS_X64_OP_Gv, DIS_X64_OP_Ew, DIS_X64_OP_NONE }, 0 },
	{ 0xB8, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_NEED_F3, "popcnt", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0xBA, DIS_X64_MODRM | DIS_X64_GROUP | DIS_X64_SUFFIX, NULL, { DIS_X64_OP_Ev, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, DIS_X64_GROUP_8 },
	{ 0xBB, DIS_X64_MODRM | DIS_X64_SUFFIX, "btc", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },
	{ 0xBC, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_NEED_F3, "tzcnt", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0xBC, DIS_X64_MODRM | DIS_X64_SUFFIX, "bsf", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0xBD, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_NEED_F3, "lzcnt", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0xBD, DIS_X64_MODRM | DIS_X64_SUFFIX, "bsr", { DIS_X64_OP_Gv, DIS_X64_OP_Ev, DIS_X64_OP_NONE }, 0 },
	{ 0xBE, DIS_X64_MODRM | DIS_X64_SUFFIX, "movsb", { DIS_X64_OP_Gv, DIS_X64_OP_Eb, DIS_X64_OP_NONE }, 0 },
	{ 0xBF, DIS_X64_MODRM | DIS_X64_SUFFIX, "movsw", { DIS_X64_OP_Gv, DIS_X64_OP_Ew, DIS_X64_OP_NONE }, 0 },
	{ 0xC0, DIS_X64_MODRM | DIS_X64_SUFFIX | DIS_X64_BYTE, "xadd", { DIS_X64_OP_Eb, DIS_X64_OP_Gb, DIS_X64_OP_NONE }, 0 },
	{ 0xC1, DIS_X64_MODRM | DIS_X64_SUFFIX, "xadd", { DIS_X64_OP_Ev, DIS_X64_OP_Gv, DIS_X64_OP_NONE }, 0 },

	/*
	 * bswap (0F C8 to 0F CF).
	 */
	{ 0xC8, DIS_X64_SUFFIX | DIS_X64_NO_16, "bswap", { DIS_X64_OP_Zv, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xC9, DIS_X64_SUFFIX | DIS_X64_NO_16, "bswap", { DIS_X64_OP_Zv, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xCA, DIS_X64_SUFFIX | DIS_X64_NO_16, "bswap", { DIS_X64_OP_Zv, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xCB, DIS_X64_SUFFIX | DIS_X64_NO_16, "bswap", { DIS_X64_OP_Zv, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xCC, DIS_X64_SUFFIX | DIS_X64_NO_16, "bswap", { DIS_X64_OP_Zv, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xCD, DIS_X64_SUFFIX | DIS_X64_NO_16, "bswap", { DIS_X64_OP_Zv, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xCE, DIS_X64_SUFFIX | DIS_X64_NO_16, "bswap", { DIS_X64_OP_Zv, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
	{ 0xCF, DIS_X64_SUFFIX | DIS_X64_NO_16, "bswap", { DIS_X64_OP_Zv, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
};

/* How many rows the table has. */
const size_t dis_x86_64_two_byte_count = sizeof(dis_x86_64_two_byte) / sizeof(dis_x86_64_two_byte[0]);

/*
 * The rows of the groups, eight for each value of the reg field of the ModRM
 * byte.  A row with no mnemonic is a value the manual leaves out.  A row with
 * no first operand takes the operands (and the size flags) of the row of the
 * opcode map that names the group.
 *
 * Values referenced: [SDM2] Appendix A, Table A-6 (Opcode Extensions for One-
 * and Two-byte Opcodes by Group Number).
 */
const struct dis_x86_64_opcode dis_x86_64_groups[DIS_X64_GROUP_COUNT][8] = {
	/* The unused group number. */
	{
		{ 0, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 1, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 2, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 3, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 4, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 5, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 6, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 7, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 }
	},

	/* Group 1: the arithmetic instructions of an immediate (80, 81, 83). */
	{
		{ 0, 0, "add", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 1, 0, "or", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 2, 0, "adc", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 3, 0, "sbb", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 4, 0, "and", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 5, 0, "sub", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 6, 0, "xor", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 7, 0, "cmp", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 }
	},

	/* Group 2: the shifts and rotates (C0, C1, D0 to D3); reg 6 is not an instruction of the manual. */
	{
		{ 0, 0, "rol", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 1, 0, "ror", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 2, 0, "rcl", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 3, 0, "rcr", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 4, 0, "shl", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 5, 0, "shr", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 6, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 7, 0, "sar", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 }
	},

	/* Group 3 on bytes (F6). */
	{
		{ 0, 0, "test", { DIS_X64_OP_Eb, DIS_X64_OP_Ib, DIS_X64_OP_NONE }, 0 },
		{ 1, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 2, 0, "not", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 3, 0, "neg", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 4, 0, "mul", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 5, 0, "imul", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 6, 0, "div", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 7, 0, "idiv", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 }
	},

	/* Group 3 on the operand size (F7). */
	{
		{ 0, 0, "test", { DIS_X64_OP_Ev, DIS_X64_OP_Iz, DIS_X64_OP_NONE }, 0 },
		{ 1, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 2, 0, "not", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 3, 0, "neg", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 4, 0, "mul", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 5, 0, "imul", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 6, 0, "div", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 7, 0, "idiv", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 }
	},

	/* Group 4: inc and dec of a byte (FE). */
	{
		{ 0, 0, "inc", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 1, 0, "dec", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 2, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 3, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 4, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 5, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 6, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 7, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 }
	},

	/* Group 5: inc, dec, indirect call and jmp, and push (FF); the far forms are not decoded. */
	{
		{ 0, DIS_X64_SUFFIX, "inc", { DIS_X64_OP_Ev, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 1, DIS_X64_SUFFIX, "dec", { DIS_X64_OP_Ev, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 2, DIS_X64_INDIRECT, "call", { DIS_X64_OP_Eq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 3, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 4, DIS_X64_INDIRECT, "jmp", { DIS_X64_OP_Eq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 5, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 6, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "push", { DIS_X64_OP_Eq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 7, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 }
	},

	/* Group 1A: pop of a register or memory (8F). */
	{
		{ 0, DIS_X64_SUFFIX | DIS_X64_FIXED_Q, "pop", { DIS_X64_OP_Eq, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 1, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 2, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 3, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 4, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 5, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 6, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 7, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 }
	},

	/* Group 11: mov of an immediate to a register or memory (C6, C7). */
	{
		{ 0, 0, "mov", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 1, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 2, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 3, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 4, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 5, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 6, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 7, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 }
	},

	/* Group 8: the bit tests of an immediate bit (0F BA). */
	{
		{ 0, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 1, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 2, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 3, 0, NULL, { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 4, 0, "bt", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 5, 0, "bts", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 6, 0, "btr", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 },
		{ 7, 0, "btc", { DIS_X64_OP_NONE, DIS_X64_OP_NONE, DIS_X64_OP_NONE }, 0 }
	}
};
