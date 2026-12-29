/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the independent x86_64 decoder and the encoder round trip.
 *
 * The decoder is written from the instruction set reference alone.  Its
 * tests are of three kinds.  The worked vectors give bytes worked out by hand
 * from the manual (the opcode maps of Appendix A and the ModRM, SIB and REX
 * rules of Chapter 2) and the instruction they must decode to, written in
 * AT&T text.  The refusal tests give byte strings the subset does not
 * contain, byte strings with a prefix the instruction does not take, and
 * every proper prefix of every worked vector, which must be refused without
 * reading past the end.  The round trip builds instructions with random
 * operands for every form the encoder is documented to take, encodes them,
 * decodes the bytes and compares the result with the instruction that was
 * built; a second round trip decodes random byte strings and checks that
 * whatever decodes can be encoded again and decodes to the same instruction.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "x86_64/x64.h"
#include "tests/x64dec.h"

/* The most bytes of one instruction (and of one vector). */
#define INSTRUCTION_SIZE	16

/* The most characters of the text of one instruction. */
#define TEXT_SIZE		256

/* How many round-trip cases the encoder test runs at least. */
#define ROUNDTRIP_CASES		200000UL

/* How many random byte strings the second round trip decodes. */
#define RANDOM_BYTE_CASES	300000UL

/*
 * One worked vector: bytes, and the text of the instruction they decode to, with how the manual gives them.
 */
struct dec_vector {
	const char *bytes;		/* hex bytes separated by spaces */
	const char *text;		/* the decoded instruction in AT&T text: operands source first, branch targets as rel(displacement); NULL when the bytes must be refused */
	const char *derivation;		/* how the bytes follow from the manual */
};

/*
 * What one operand position of a round-trip form is built from.
 */
enum rt_kind {
	RK_NONE,
	RK_R8, RK_R16, RK_R32, RK_R64,		/* a general register of that size */
	RK_RM8, RK_RM16, RK_RM32, RK_RM64,	/* a register or a memory operand */
	RK_M,					/* a memory operand */
	RK_X,					/* an XMM register */
	RK_XM,					/* an XMM register or a memory operand */
	RK_I8,					/* -128 to 255, compared in 8 bits */
	RK_I16,					/* -32768 to 65535, compared in 16 bits */
	RK_I32,					/* -2^31 to 2^32 - 1, compared in 32 bits */
	RK_I32S,				/* -2^31 to 2^31 - 1, sign-extended */
	RK_I8U,					/* 0 to 255 (a shift count, the operand of int) */
	RK_I64,					/* any 64-bit value */
	RK_REL,					/* a branch target with a symbol */
	RK_REL8,				/* the same with a displacement of one byte (the loops) */
	RK_CL,					/* the register %cl */
	RK_ST0,					/* %st */
	RK_STI,					/* %st(i) */
	RK_IND					/* an indirect call or jump: a 64-bit register or memory with the indirect flag */
};

/*
 * One form of the round trip: a mnemonic and what its operands are built from.
 */
struct rt_form {
	char mnemonic[16];
	int lock;
	int segment_ok;			/* a memory operand may carry a segment */
	unsigned count;
	unsigned kinds[3];
};

/* The most forms the round trip builds. */
#define RT_FORM_MAX	1024

/* The names of the general registers by size, in the order of the register file; the text of the decoded instructions uses these. */
static const char *const names64[16] = {
	"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
	"r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"
};
static const char *const names32[16] = {
	"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
	"r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"
};
static const char *const names16[16] = {
	"ax", "cx", "dx", "bx", "sp", "bp", "si", "di",
	"r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"
};
static const char *const names8[16] = {
	"al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil",
	"r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"
};

/* The sixteen conditions in the decoder's spelling, by the tttn code. */
static const char *const condition_names[16] = {
	"o", "no", "b", "ae", "e", "ne", "be", "a",
	"s", "ns", "p", "np", "l", "ge", "le", "g"
};

/*
 * One other name the encoder takes for a condition, and the code it stands for.
 */
struct condition_alias {
	const char *alias;
	unsigned code;
};

/* The other names of the conditions, as the encoder's documentation lists them. */
static const struct condition_alias condition_aliases[] = {
	{ "z", 4 }, { "nz", 5 }, { "c", 2 }, { "nc", 3 }, { "nae", 2 }, { "nb", 3 },
	{ "na", 6 }, { "nbe", 7 }, { "pe", 10 }, { "po", 11 }, { "nge", 12 },
	{ "nl", 13 }, { "ng", 14 }, { "nle", 15 }
};

/*
 * The instructions of the encoder's own worked list (and more), as bytes and the text they decode to.
 */
static const struct dec_vector known_vectors[] = {
	/* The start-file instructions with the bytes worked out for the encoder. */
	{ "48 31 ED", "xorq %rbp, %rbp", "XOR r/m64,r64 = REX.W 31 /r; ModRM 11 101 101: reg rbp, rm rbp" },
	{ "49 89 E4", "movq %rsp, %r12", "MOV r/m64,r64 = REX.W 89 /r; REX 0100 1001 (W, B); ModRM 11 100 100: reg rsp, rm = r12 (B, 100)" },
	{ "49 8B 3C 24", "movq 0(%r12), %rdi", "8B /r; ModRM 00 111 100: reg rdi, rm 100 means SIB; SIB 00 100 100: no index, base 100 + B = r12" },
	{ "49 8D 74 24 08", "leaq 8(%r12), %rsi", "LEA = REX.W 8D /r; ModRM 01 110 100: reg rsi, SIB, disp8; SIB 24; disp8 08" },
	{ "49 8D 54 FC 10", "leaq 16(%r12,%rdi,8), %rdx", "ModRM 01 010 100; SIB 11 111 100: scale 8, index rdi, base r12 (B); disp8 10" },
	{ "48 8B 6C 24 18", "movq 24(%rsp), %rbp", "8B /r; ModRM 01 101 100; SIB 24; disp8 18" },
	{ "48 81 F8 01 F0 FF FF", "cmpq $-4095, %rax", "81 /7 id: ModRM 11 111 000; imm32 FFFFF001 sign-extended" },
	{ "48 83 E4 F0", "andq $-16, %rsp", "83 /4 ib: ModRM 11 100 100; imm8 F0 sign-extended" },
	{ "41 FF D4", "call *%r12", "FF /2: ModRM 11 010 100; REX.B makes rm r12; 64-bit by default" },
	{ "41 54", "pushq %r12", "50 + rd with REX.B: 54 is 50 + 4, so r12" },
	{ "48 C7 C0 A9 00 00 00", "movq $169, %rax", "C7 /0 id: ModRM 11 000 000" },
	{ "48 8B 1C 24", "movq 0(%rsp), %rbx", "8B /r; ModRM 00 011 100; SIB 24" },
	{ "CD C2", "int $194", "CD ib" },
	{ "F3 90", "pause", "PAUSE is F3 90" },
	{ "0F 05", "syscall", "SYSCALL = 0F 05" },
	{ "C3", "ret", "RET = C3" },
	{ "0F 0B", "ud2", "UD2 = 0F 0B" },
	{ "90", "nop", "NOP = 90" },
	{ "99", "cltd", "CWD/CDQ = 99" },
	{ "48 99", "cqto", "CQO = REX.W 99" },
	{ "48 85 C0", "testq %rax, %rax", "TEST r/m64,r64 = REX.W 85 /r; ModRM 11 000 000" },

	/* Calls, jumps and conditions. */
	{ "FF D0", "call *%rax", "FF /2; ModRM 11 010 000" },
	{ "FF E0", "jmp *%rax", "FF /4; ModRM 11 100 000" },
	{ "FF 20", "jmp *0(%rax)", "FF /4; ModRM 00 100 000: memory (%rax)" },
	{ "FF 50 08", "call *8(%rax)", "FF /2; ModRM 01 010 000; disp8 08" },
	{ "E8 00 00 00 00", "call rel(0)", "CALL rel32 = E8 cd" },
	{ "E9 FB FF FF FF", "jmp rel(-5)", "JMP rel32 = E9 cd; FFFFFFFB is -5" },
	{ "0F 84 10 00 00 00", "je rel(16)", "Jcc rel32 = 0F 80+cc cd; cc 0100 is E" },
	{ "0F 8C 00 01 00 00", "jl rel(256)", "cc 1100 is L" },
	{ "0F 8B 00 00 00 80", "jnp rel(-2147483648)", "cc 1011 is NP" },
	{ "0F 94 C0", "sete %al", "SETcc r/m8 = 0F 90+cc; ModRM 11 000 000" },
	{ "40 0F 9C C6", "setl %sil", "ModRM 11 000 110: rm 6 is sil with a REX byte" },
	{ "41 0F 9F C7", "setg %r15b", "REX.B: rm 7 + 8 = r15b" },

	/* Moves, immediates and the byte registers. */
	{ "40 B6 01", "movb $1, %sil", "B0 + rb with a REX byte: 6 is sil" },
	{ "B0 05", "movb $5, %al", "B0 ib" },
	{ "B8 78 56 34 12", "movl $305419896, %eax", "B8 + rd id" },
	{ "41 B9 78 56 34 12", "movl $305419896, %r9d", "B8 + 1 with REX.B: r9d" },
	{ "48 B8 EF CD AB 89 67 45 23 01", "movabsq $81985529216486895, %rax", "REX.W B8 + rd io: a 64-bit immediate" },
	{ "66 B8 FF BF", "movw $-16385, %ax", "66 B8 + rw iw: BFFF sign-extended" },
	{ "66 C7 00 FF FF", "movw $-1, 0(%rax)", "66 C7 /0 iw" },
	{ "C7 00 05 00 00 00", "movl $5, 0(%rax)", "C7 /0 id" },
	{ "C6 00 80", "movb $-128, 0(%rax)", "C6 /0 ib" },
	{ "66 44 89 C8", "movw %r9w, %ax", "66 is the operand size; REX.R makes reg r9; ModRM 11 001 000" },
	{ "40 88 F0", "movb %sil, %al", "88 /r with REX: reg 6 is sil, rm 0 is al" },
	{ "88 C1", "movb %al, %cl", "88 /r; ModRM 11 000 001" },
	{ "48 0F AF C3", "imulq %rbx, %rax", "IMUL r64,r/m64 = REX.W 0F AF /r; ModRM 11 000 011" },
	{ "6B C3 05", "imull $5, %ebx, %eax", "IMUL r32,r/m32,imm8 = 6B /r ib" },
	{ "48 69 C3 00 01 00 00", "imulq $256, %rbx, %rax", "IMUL r64,r/m64,imm32 = REX.W 69 /r id" },
	{ "66 69 C3 00 01", "imulw $256, %bx, %ax", "66 69 /r iw" },

	/* The ALU forms, with a memory operand. */
	{ "48 83 C0 7F", "addq $127, %rax", "83 /0 ib" },
	{ "48 81 C0 80 00 00 00", "addq $128, %rax", "81 /0 id" },
	{ "83 C0 FF", "addl $-1, %eax", "83 /0 ib; imm8 FF is -1" },
	{ "80 E0 FF", "andb $-1, %al", "80 /4 ib; the byte FF is -1 sign-extended" },
	{ "66 83 C0 FF", "addw $-1, %ax", "66 83 /0 ib" },
	{ "81 F0 00 00 00 80", "xorl $-2147483648, %eax", "81 /6 id" },
	{ "48 8B 44 24 10", "movq 16(%rsp), %rax", "8B /r; ModRM 01 000 100; SIB 24; disp8" },
	{ "48 8B 83 80 00 00 00", "movq 128(%rbx), %rax", "ModRM 10 000 011: disp32 80" },
	{ "48 8B 5D 00", "movq 0(%rbp), %rbx", "rbp as base needs mod 01 with disp8 0 (mod 00 rm 101 is RIP)" },
	{ "49 8B 5D 00", "movq 0(%r13), %rbx", "r13 has the same low bits as rbp" },
	{ "48 8B 04 25 00 01 00 00", "movq 256, %rax", "ModRM 00 000 100; SIB 00 100 101: no base, no index; disp32" },
	{ "48 8B 05 08 00 00 00", "movq 8(%rip), %rax", "ModRM 00 000 101: RIP + disp32" },
	{ "4A 8B 04 D5 00 00 00 00", "movq 0(,%r10,8), %rax", "SIB 11 010 101: index r10 (X), no base, disp32" },
	{ "48 8B 04 5D 10 00 00 00", "movq 16(,%rbx,2), %rax", "SIB 01 011 101: scale 2, index rbx, disp32 10" },
	{ "4B 8B 4C E5 00", "movq 0(%r13,%r12,8), %rcx", "REX.W X B; ModRM 01 001 100; SIB 11 100 101: index 100 with X is r12; base r13; disp8 0" },
	{ "49 8B 04 25 78 56 34 12", "movq 305419896, %rax", "SIB 25: base 101 with mod 00 is no base whatever REX.B says (REX.B would make it r13), so absolute" },
	{ "49 8B 05 08 00 00 00", "movq 8(%rip), %rax", "ModRM 05: mod 00 rm 101 is RIP whatever REX.B says" },
	{ "4A 8B 44 44 FF", "movq -1(%rsp,%r8,2), %rax", "SIB 01 000 100: index r8 (X, 000), base rsp; disp8 FF" },
	{ "4A 8B 44 25 00", "movq 0(%rbp,%r12,1), %rax", "REX.W+X; base rbp mod 01 disp8 0; SIB 00 100 101" },
	{ "4A 8B 44 65 08", "movq 8(%rbp,%r12,2), %rax", "REX.W+X; scale 2; SIB 01 100 101; disp8 08" },
	{ "4B 8B 84 A5 00 01 00 00", "movq 256(%r13,%r12,4), %rax", "REX.W+X+B; mod 10; SIB 10 100 101; disp32 256" },
	{ "4B 8B 44 E5 F8", "movq -8(%r13,%r12,8), %rax", "REX.W+X+B; mod 01; SIB 11 100 101; disp8 -8" },
	{ "42 8B 84 A5 00 01 00 00", "movl 256(%rbp,%r12,4), %eax", "REX.X; 32-bit; mod 10; SIB 10 100 101; disp32 256" },
	{ "48 01 D8", "addq %rbx, %rax", "ADD r/m64,r64 = REX.W 01 /r; reg rbx, rm rax" },
	{ "F6 C1 01", "testb $1, %cl", "F6 /0 ib: ModRM 11 000 001" },
	{ "A9 00 01 00 00", "testl $256, %eax", "A9 id" },
	{ "48 F7 D8", "negq %rax", "F7 /3: ModRM 11 011 000" },
	{ "F7 D0", "notl %eax", "F7 /2" },
	{ "48 F7 F9", "idivq %rcx", "F7 /7: ModRM 11 111 001" },
	{ "F7 F1", "divl %ecx", "F7 /6" },
	{ "48 C1 E0 03", "shlq $3, %rax", "C1 /4 ib" },
	{ "48 C1 E8 3F", "shrq $63, %rax", "C1 /5 ib" },
	{ "C1 F8 02", "sarl $2, %eax", "C1 /7 ib" },
	{ "48 D3 E8", "shrq %cl, %rax", "D3 /5" },
	{ "D2 E0", "shlb %cl, %al", "D2 /4" },
	{ "48 8D 04 25 00 00 00 00", "leaq 0, %rax", "8D /r; absolute" },
	{ "8D 04 88", "leal 0(%rax,%rcx,4), %eax", "8D /r without REX.W: leal; SIB 10 001 000" },

	/* Extensions and sign extension. */
	{ "0F B6 C1", "movzbl %cl, %eax", "MOVZX r32,r/m8 = 0F B6 /r" },
	{ "0F B7 C1", "movzwl %cx, %eax", "MOVZX r32,r/m16 = 0F B7 /r" },
	{ "48 0F B6 C1", "movzbq %cl, %rax", "REX.W 0F B6" },
	{ "48 0F B7 C1", "movzwq %cx, %rax", "REX.W 0F B7" },
	{ "66 0F B6 C1", "movzbw %cl, %ax", "66 0F B6" },
	{ "40 0F B6 C6", "movzbl %sil, %eax", "ModRM 11 000 110: rm 6 is sil with REX" },
	{ "0F BE C1", "movsbl %cl, %eax", "MOVSX r32,r/m8 = 0F BE /r" },
	{ "0F BF C1", "movswl %cx, %eax", "MOVSX r32,r/m16 = 0F BF /r" },
	{ "48 0F BE C1", "movsbq %cl, %rax", "REX.W 0F BE" },
	{ "48 0F BF C1", "movswq %cx, %rax", "REX.W 0F BF" },
	{ "66 0F BE C1", "movsbw %cl, %ax", "66 0F BE" },
	{ "48 63 C3", "movslq %ebx, %rax", "MOVSXD r64,r/m32 = REX.W 63 /r" },
	{ "48 63 00", "movslq 0(%rax), %rax", "REX.W 63 /r with memory" },

	/* Scalar floating point and the move between the register files. */
	{ "F3 0F 58 C1", "addss %xmm1, %xmm0", "ADDSS = F3 0F 58 /r" },
	{ "F2 0F 59 C1", "mulsd %xmm1, %xmm0", "MULSD = F2 0F 59 /r" },
	{ "F3 0F 5C C1", "subss %xmm1, %xmm0", "SUBSS = F3 0F 5C /r" },
	{ "F2 0F 5E C1", "divsd %xmm1, %xmm0", "DIVSD = F2 0F 5E /r" },
	{ "0F 2E C1", "ucomiss %xmm1, %xmm0", "UCOMISS = 0F 2E /r" },
	{ "66 0F 2E C1", "ucomisd %xmm1, %xmm0", "UCOMISD = 66 0F 2E /r" },
	{ "0F 57 C0", "xorps %xmm0, %xmm0", "XORPS = 0F 57 /r" },
	{ "F3 0F 5A C1", "cvtss2sd %xmm1, %xmm0", "CVTSS2SD = F3 0F 5A /r" },
	{ "F2 0F 5A C1", "cvtsd2ss %xmm1, %xmm0", "CVTSD2SS = F2 0F 5A /r" },
	{ "F2 48 0F 2C C0", "cvttsd2siq %xmm0, %rax", "CVTTSD2SI r64,xmm/m64 = F2 REX.W 0F 2C /r" },
	{ "F3 0F 2C C0", "cvttss2sil %xmm0, %eax", "CVTTSS2SI r32,xmm/m32 = F3 0F 2C /r" },
	{ "F2 0F 2A C0", "cvtsi2sdl %eax, %xmm0", "CVTSI2SD xmm,r/m32 = F2 0F 2A /r" },
	{ "F3 4D 0F 2A C8", "cvtsi2ssq %r8, %xmm9", "F3 REX.W+R+B 0F 2A /r: reg xmm9, rm r8" },
	{ "0F 28 C1", "movaps %xmm1, %xmm0", "MOVAPS xmm,xmm/m128 = 0F 28 /r" },
	{ "0F 29 C1", "movaps %xmm0, %xmm1", "MOVAPS xmm/m128,xmm = 0F 29 /r: reg xmm0, rm xmm1" },
	{ "F3 0F 10 04 24", "movss 0(%rsp), %xmm0", "MOVSS xmm,m32 = F3 0F 10 /r" },
	{ "F2 45 0F 11 00", "movsd %xmm8, 0(%r8)", "MOVSD m64,xmm = F2 0F 11 /r; REX.R + B" },
	{ "66 48 0F 7E C8", "movq %xmm1, %rax", "MOVQ r/m64,xmm = 66 REX.W 0F 7E /r; reg xmm1, rm rax" },
	{ "66 48 0F 6E C8", "movq %rax, %xmm1", "MOVQ xmm,r/m64 = 66 REX.W 0F 6E /r" },
	{ "66 4D 0F 7E CA", "movq %xmm9, %r10", "REX.W+R+B: reg xmm9, rm r10" },

	/* x87. */
	{ "D9 E0", "fchs", "FCHS = D9 E0" },
	{ "D8 C3", "fadd %st(3), %st", "FADD ST(0),ST(i) = D8 C0+i" },
	{ "D8 C9", "fmul %st(1), %st", "FMUL ST(0),ST(i) = D8 C8+i" },
	{ "D8 E1", "fsub %st(1), %st", "FSUB ST(0),ST(i) = D8 E0+i" },
	{ "D8 F1", "fdiv %st(1), %st", "FDIV ST(0),ST(i) = D8 F0+i" },
	{ "DD D9", "fstp %st(1)", "FSTP ST(i) = DD D8+i" },
	{ "DF E9", "fucomip %st(1), %st", "FUCOMIP ST(0),ST(i) = DF E8+i" },
	{ "D9 C2", "fld %st(2)", "FLD ST(i) = D9 C0+i" },
	{ "D9 04 24", "flds 0(%rsp)", "FLD m32fp = D9 /0" },
	{ "DD 04 24", "fldl 0(%rsp)", "FLD m64fp = DD /0" },
	{ "DB 2C 24", "fldt 0(%rsp)", "FLD m80fp = DB /5" },
	{ "D9 1C 24", "fstps 0(%rsp)", "FSTP m32fp = D9 /3" },
	{ "DD 1C 24", "fstpl 0(%rsp)", "FSTP m64fp = DD /3" },
	{ "DB 3C 24", "fstpt 0(%rsp)", "FSTP m80fp = DB /7" },
	{ "DB 04 24", "fildl 0(%rsp)", "FILD m32int = DB /0" },
	{ "DF 2C 24", "fildq 0(%rsp)", "FILD m64int = DF /5" },
	{ "DB 1C 24", "fistpl 0(%rsp)", "FISTP m32int = DB /3" },
	{ "DF 3C 24", "fistpq 0(%rsp)", "FISTP m64int = DF /7" },
	{ "D9 3C 24", "fnstcw 0(%rsp)", "FNSTCW m2byte = D9 /7" },
	{ "D9 2C 24", "fldcw 0(%rsp)", "FLDCW m2byte = D9 /5" },
	{ "D9 30", "fnstenv 0(%rax)", "FNSTENV m28byte = D9 /6" },
	{ "D9 75 E4", "fnstenv -28(%rbp)", "FNSTENV m28byte = D9 /6 with disp8" },
	{ "41 D9 30", "fnstenv 0(%r8)", "REX.B; FNSTENV m28byte = D9 /6" },
	{ "D9 34 24", "fnstenv 0(%rsp)", "FNSTENV m28byte = D9 /6 with SIB" },
	{ "D9 20", "fldenv 0(%rax)", "FLDENV m28byte = D9 /4" },
	{ "D9 65 E4", "fldenv -28(%rbp)", "FLDENV m28byte = D9 /4 with disp8" },
	{ "41 D9 20", "fldenv 0(%r8)", "REX.B; FLDENV m28byte = D9 /4" },
	{ "D9 24 24", "fldenv 0(%rsp)", "FLDENV m28byte = D9 /4 with SIB" },
	{ "DB E2", "fnclex", "FNCLEX = DB E2" },

	/* Atomics and the thread pointer. */
	{ "F0 48 0F B1 0B", "lock cmpxchgq %rcx, 0(%rbx)", "LOCK CMPXCHG r/m64,r64 = F0 REX.W 0F B1 /r" },
	{ "F0 0F C1 03", "lock xaddl %eax, 0(%rbx)", "LOCK XADD r/m32,r32 = F0 0F C1 /r" },
	{ "48 87 03", "xchgq %rax, 0(%rbx)", "XCHG r/m64,r64 = REX.W 87 /r" },
	{ "86 03", "xchgb %al, 0(%rbx)", "XCHG r/m8,r8 = 86 /r" },
	{ "F0 48 01 03", "lock addq %rax, 0(%rbx)", "LOCK ADD r/m64,r64" },
	{ "F0 83 2B 01", "lock subl $1, 0(%rbx)", "LOCK SUB r/m32,imm8 = F0 83 /5 ib" },
	{ "0F AE F0", "mfence", "MFENCE = 0F AE F0" },
	{ "64 48 8B 04 25 00 00 00 00", "movq %fs:0, %rax", "64 is the FS segment override; REX.W 8B /r; SIB 25: absolute disp32 0" },
	{ "64 48 8B 00", "movq %fs:0(%rax), %rax", "64 REX.W 8B /r; ModRM 00 000 000" },
	{ "64 F0 48 01 03", "lock addq %rax, %fs:0(%rbx)", "the prefixes F0 and 64 in either order" },
	{ "F0 48 0F C7 0B", "lock cmpxchg16b 0(%rbx)", "CMPXCHG16B m128 = REX.W 0F C7 /1; ModRM 00 001 011" },
	{ "0F C7 0B", "cmpxchg8b 0(%rbx)", "CMPXCHG8B m64 = 0F C7 /1" },
	{ "F0 0F BA 2B 07", "lock btsl $7, 0(%rbx)", "BTS r/m32,imm8 = 0F BA /5 ib; ModRM 00 101 011" },
	{ "F0 48 0F B3 03", "lock btrq %rax, 0(%rbx)", "BTR r/m64,r64 = REX.W 0F B3 /r" },
	{ "F0 F7 13", "lock notl 0(%rbx)", "NOT r/m32 = F7 /2; ModRM 00 010 011" },
	{ "F0 F6 1B", "lock negb 0(%rbx)", "NEG r/m8 = F6 /3" },
	{ "F0 11 03", "lock adcl %eax, 0(%rbx)", "ADC r/m32,r32 = 11 /r" },

	/* Carry arithmetic, rotates, double shifts, multiplication. */
	{ "48 11 D1", "adcq %rdx, %rcx", "ADC r/m64,r64 = REX.W 11 /r; ModRM 11 010 001" },
	{ "83 D0 00", "adcl $0, %eax", "ADC r/m32,imm8 = 83 /2 ib; ModRM 11 010 000" },
	{ "48 19 C0", "sbbq %rax, %rax", "SBB r/m64,r64 = REX.W 19 /r" },
	{ "48 83 DA 00", "sbbq $0, %rdx", "SBB r/m64,imm8 = REX.W 83 /3 ib; ModRM 11 011 010" },
	{ "66 C1 C0 08", "rolw $8, %ax", "ROL r/m16,imm8 = 66 C1 /0 ib" },
	{ "48 D3 C8", "rorq %cl, %rax", "ROR r/m64,CL = REX.W D3 /1; ModRM 11 001 000" },
	{ "48 0F A4 C2 03", "shldq $3, %rax, %rdx", "SHLD r/m64,r64,imm8 = REX.W 0F A4 /r ib; reg rax, rm rdx" },
	{ "48 0F AD D0", "shrdq %cl, %rdx, %rax", "SHRD r/m64,r64,CL = REX.W 0F AD /r; reg rdx, rm rax" },
	{ "48 F7 E1", "mulq %rcx", "MUL r/m64 = REX.W F7 /4; ModRM 11 100 001" },
	{ "F6 23", "mulb 0(%rbx)", "MUL r/m8 = F6 /4" },
	{ "F7 E9", "imull %ecx", "IMUL r/m32 = F7 /5" },

	/* Bits, conditional moves, the byte swap. */
	{ "48 0F A3 C1", "btq %rax, %rcx", "BT r/m64,r64 = REX.W 0F A3 /r" },
	{ "0F BA E0 1F", "btl $31, %eax", "BT r/m32,imm8 = 0F BA /4 ib; ModRM 11 100 000" },
	{ "0F BA F8 09", "btcl $9, %eax", "BTC r/m32,imm8 = 0F BA /7 ib" },
	{ "48 0F BC C7", "bsfq %rdi, %rax", "BSF r64,r/m64 = REX.W 0F BC /r: reg rax, rm rdi" },
	{ "0F BD 07", "bsrl 0(%rdi), %eax", "BSR r32,r/m32 = 0F BD /r" },
	{ "48 0F 44 C1", "cmoveq %rcx, %rax", "CMOVE r64,r/m64 = REX.W 0F 44 /r" },
	{ "66 0F 4C 03", "cmovlw 0(%rbx), %ax", "CMOVL r16,r/m16 = 66 0F 4C /r" },
	{ "49 0F C9", "bswapq %r9", "BSWAP r64 = REX.W 0F C8+rd; REX.B makes 1 r9" },
	{ "0F C8", "bswapl %eax", "BSWAP r32 = 0F C8+rd" },

	/* Control: the loops, the traps, the flags, and the return with a repeat prefix. */
	{ "E2 FE", "loop rel(-2)", "LOOP rel8 = E2 cb" },
	{ "E1 05", "loope rel(5)", "LOOPE rel8 = E1 cb" },
	{ "E0 05", "loopne rel(5)", "LOOPNE rel8 = E0 cb" },
	{ "E3 05", "jrcxz rel(5)", "JRCXZ rel8 = E3 cb" },
	{ "CC", "int3", "INT3 = CC" },
	{ "F5", "cmc", "CMC = F5" },
	{ "F8", "clc", "CLC = F8" },
	{ "F9", "stc", "STC = F9" },
	{ "F3 C3", "rep ret", "F3 before RET = C3, which the processor ignores" },
	{ "8F 00", "popq 0(%rax)", "POP r/m64 = 8F /0; 64-bit by default" },
	{ "41 8F 45 08", "popq 8(%r13)", "8F /0; ModRM 01 000 101 with REX.B: r13, disp8 08" },

	/* The moves of a quadword within the vector registers. */
	{ "F3 0F 7E C1", "movq %xmm1, %xmm0", "MOVQ xmm1,xmm2/m64 = F3 0F 7E /r: reg xmm0, rm xmm1" },
	{ "66 0F D6 03", "movq %xmm0, 0(%rbx)", "MOVQ xmm2/m64,xmm1 = 66 0F D6 /r" },

	/* The segments and the 32-bit addresses. */
	{ "26 8B 07", "movl %es:0(%rdi), %eax", "26 is the ES segment override" },
	{ "2E 48 8B 07", "movq %cs:0(%rdi), %rax", "2E is the CS segment override" },
	{ "36 8B 45 08", "movl %ss:8(%rbp), %eax", "36 is the SS segment override" },
	{ "3E 89 07", "movl %eax, %ds:0(%rdi)", "3E is the DS segment override" },
	{ "65 48 8B 04 25 10 00 00 00", "movq %gs:16, %rax", "65 is the GS segment override; SIB 25: absolute disp32" },
	{ "67 8B 00", "movl 0(%eax), %eax", "67 makes the address 32 bits: the base is eax" },
	{ "67 41 8B 44 88 04", "movl 4(%r8d,%ecx,4), %eax", "67, REX.B; ModRM 01 000 100; SIB 10 001 000: scale 4, index ecx, base r8d" },
	{ "67 8B 05 08 00 00 00", "movl 8(%eip), %eax", "67 with ModRM 05: EIP + disp32" },
	{ "67 65 8B 03", "movl %gs:0(%ebx), %eax", "67 and 65 together" }
};

/*
 * Encodings the encoder never writes that mean the same as a form it does: the other direction of a register-to-register operation, the shift by one, the accumulator, the short jumps.
 */
static const struct dec_vector alternative_vectors[] = {
	{ "48 03 C3", "addq %rbx, %rax", "ADD r64,r/m64 = REX.W 03 /r: the same as 01 /r with the registers swapped; ModRM 11 000 011" },
	{ "8B C3", "movl %ebx, %eax", "MOV r32,r/m32 = 8B /r" },
	{ "8A C3", "movb %bl, %al", "MOV r8,r/m8 = 8A /r" },
	{ "2B C3", "subl %ebx, %eax", "SUB r32,r/m32 = 2B /r" },
	{ "33 C3", "xorl %ebx, %eax", "XOR r32,r/m32 = 33 /r" },
	{ "3B C3", "cmpl %ebx, %eax", "CMP r32,r/m32 = 3B /r" },
	{ "23 C3", "andl %ebx, %eax", "AND r32,r/m32 = 23 /r" },
	{ "0B C3", "orl %ebx, %eax", "OR r32,r/m32 = 0B /r" },
	{ "48 D1 E0", "shlq $1, %rax", "SHL r/m64,1 = REX.W D1 /4" },
	{ "D1 E8", "shrl $1, %eax", "SHR r/m32,1 = D1 /5" },
	{ "D0 F8", "sarb $1, %al", "SAR r/m8,1 = D0 /7" },
	{ "66 D1 E0", "shlw $1, %ax", "66 D1 /4: SHL r/m16,1" },
	{ "66 D1 E8", "shrw $1, %ax", "66 D1 /5" },
	{ "66 D1 F8", "sarw $1, %ax", "66 D1 /7" },
	{ "66 C1 E0 05", "shlw $5, %ax", "66 C1 /4 ib" },
	{ "66 D3 E0", "shlw %cl, %ax", "66 D3 /4" },
	{ "05 00 01 00 00", "addl $256, %eax", "ADD EAX,imm32 = 05 id" },
	{ "48 05 00 01 00 00", "addq $256, %rax", "REX.W 05 id" },
	{ "04 7F", "addb $127, %al", "ADD AL,imm8 = 04 ib" },
	{ "66 05 34 12", "addw $4660, %ax", "66 05 iw" },
	{ "3D FF FF FF FF", "cmpl $-1, %eax", "CMP EAX,imm32 = 3D id" },
	{ "24 0F", "andb $15, %al", "AND AL,imm8 = 24 ib" },
	{ "0C 80", "orb $-128, %al", "OR AL,imm8 = 0C ib" },
	{ "34 01", "xorb $1, %al", "XOR AL,imm8 = 34 ib" },
	{ "2C 01", "subb $1, %al", "SUB AL,imm8 = 2C ib" },
	{ "A8 01", "testb $1, %al", "TEST AL,imm8 = A8 ib" },
	{ "66 A9 34 12", "testw $4660, %ax", "66 A9 iw" },
	{ "48 A9 00 01 00 00", "testq $256, %rax", "REX.W A9 id" },
	{ "74 05", "je rel(5)", "Jcc rel8 = 70+cc cb" },
	{ "7F FE", "jg rel(-2)", "cc 1111 is G" },
	{ "EB FE", "jmp rel(-2)", "JMP rel8 = EB cb" },
	{ "0F 10 C1", NULL, "MOVUPS is not in the subset" },
	{ "F3 0F 10 C1", "movss %xmm1, %xmm0", "MOVSS xmm,xmm/m32 = F3 0F 10 /r: reg xmm0, rm xmm1" },
	{ "F3 0F 11 C1", "movss %xmm0, %xmm1", "MOVSS xmm/m32,xmm = F3 0F 11 /r: reg xmm0, rm xmm1" },
	{ "F2 0F 11 C1", "movsd %xmm0, %xmm1", "F2 0F 11 /r" },
	{ "C6 C0 05", "movb $5, %al", "C6 /0 ib with a register" },
	{ "C7 C0 05 00 00 00", "movl $5, %eax", "C7 /0 id with a register" },
	{ "89 C3", "movl %eax, %ebx", "89 /r; reg eax, rm ebx" },
	{ "87 D8", "xchgl %ebx, %eax", "XCHG r/m32,r32 = 87 /r with two registers: reg ebx, rm eax" },
	{ "48 8D 00", "leaq 0(%rax), %rax", "LEA with a base only" },
	{ "13 C3", "adcl %ebx, %eax", "ADC r32,r/m32 = 13 /r" },
	{ "15 00 01 00 00", "adcl $256, %eax", "ADC EAX,imm32 = 15 id" },
	{ "1C 01", "sbbb $1, %al", "SBB AL,imm8 = 1C ib" },
	{ "D1 D0", "rcll $1, %eax", "RCL r/m32,1 = D1 /2" },
	{ "48 D1 D8", "rcrq $1, %rax", "RCR r/m64,1 = REX.W D1 /3" },
	{ "91", "xchgl %ecx, %eax", "XCHG EAX,r32 = 90+rd" },
	{ "48 93", "xchgq %rbx, %rax", "XCHG RAX,r64 = REX.W 90+rd" },
	{ "41 90", "xchgl %r8d, %eax", "90 with REX.B: r8d" },
	{ "66 97", "xchgw %di, %ax", "XCHG AX,r16 = 66 90+rw" },
	{ "8F C0", "popq %rax", "8F /0 with a register" },
	{ "6A 00", NULL, "PUSH imm8 is not in the subset" }
};

/* The state of the linear congruential generator that drives the round trip; fixed seed, so a failure repeats. */
static uint32_t random_state;

/* How many round-trip cases were encoded and decoded, how many did not decode to what was built, and how many the encoder refused. */
static unsigned long roundtrip_cases;
static unsigned long roundtrip_mismatches;
static unsigned long roundtrip_refused;

/* The forms of the round trip: built once from the instruction list of the encoder's documentation. */
static struct rt_form rt_forms[RT_FORM_MAX];
static unsigned rt_form_count;

/* Forward declarations. */
static unsigned hex_bytes(const char *text, unsigned char *out);
static int decode_exact(const unsigned char *bytes, size_t length, struct x64dec_inst *out);
static void format_operand(char *buffer, const struct x64_asm_operand *operand);
static void format_instruction(char *buffer, const struct x64dec_inst *inst);
static void check_vector(const struct dec_vector *vector);
static void check_refused(const char *bytes);
static void check_built(const unsigned char *bytes, unsigned length, const char *text);
static uint32_t random_next(void);
static uint32_t random_below(uint32_t limit);
static int64_t random_immediate(unsigned kind);
static void random_register(struct x64_asm_operand *operand, unsigned size);
static void random_memory(struct x64_asm_operand *operand, int allow_symbol, int allow_segment);
static void random_operand(struct x64_asm_operand *operand, unsigned kind, int allow_segment, int *has_symbol);
static void add_form(const char *mnemonic, int lock, unsigned kind0, unsigned kind1, unsigned kind2);
static void build_forms(void);
static int operands_equal(const struct x64_asm_operand *expected, const struct x64_asm_operand *actual, unsigned kind);
static void run_roundtrip_case(const struct rt_form *form);
static void run_random_bytes(unsigned long count);

/* Checks dec known bytes. */
static void
test_dec_known_bytes(void)
{
	unsigned index;

	/* Every worked vector decodes to the instruction it was worked out for. */
	for (index = 0;
	     index < ZC_COUNTOF(known_vectors);
	     index++)
		check_vector(&known_vectors[index]);
}

/* Checks dec alternative forms. */
static void
test_dec_alternative_forms(void)
{
	static const char *const alu_stems[8] = { "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp" };
	static const char *const group1_stems[8] = { "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp" };
	static const char *const shift_stems[8] = { "rol", "ror", "rcl", "rcr", "shl", "shr", NULL, "sar" };
	static const char *const unary_stems[8] = { "test", NULL, "not", "neg", "mul", "imul", "div", "idiv" };
	unsigned char bytes[INSTRUCTION_SIZE];
	char text[TEXT_SIZE];
	unsigned index;
	unsigned digit;
	unsigned base;
	unsigned opcode;
	unsigned condition;
	unsigned number;

	/* The encodings the encoder does not write decode to the form it does write. */
	for (index = 0;
	     index < ZC_COUNTOF(alternative_vectors);
	     index++)
		check_vector(&alternative_vectors[index]);

	/* The six forms of each ALU operation (opcodes 00 to 3D, the operation in bits 5:3 and the form in bits 2:0): Eb,Gb; Ev,Gv; Gb,Eb; Gv,Ev; AL,Ib; rAX,Iz; with ModRM D8 (reg 3, rm 0) where there is one.  The two operations that carry a carry flag are not in the subset. */
	for (index = 0;
	     index < 8;
	     index++) {
		base = index * 8;
		bytes[1] = 0xD8;
		bytes[0] = (unsigned char)(base + 0);
		sprintf(text, "%sb %%bl, %%al", alu_stems[index] == NULL ? "" : alu_stems[index]);
		check_built(bytes, 2, alu_stems[index] == NULL ? NULL : text);
		bytes[0] = (unsigned char)(base + 1);
		sprintf(text, "%sl %%ebx, %%eax", alu_stems[index] == NULL ? "" : alu_stems[index]);
		check_built(bytes, 2, alu_stems[index] == NULL ? NULL : text);
		bytes[0] = (unsigned char)(base + 2);
		sprintf(text, "%sb %%al, %%bl", alu_stems[index] == NULL ? "" : alu_stems[index]);
		check_built(bytes, 2, alu_stems[index] == NULL ? NULL : text);
		bytes[0] = (unsigned char)(base + 3);
		sprintf(text, "%sl %%eax, %%ebx", alu_stems[index] == NULL ? "" : alu_stems[index]);
		check_built(bytes, 2, alu_stems[index] == NULL ? NULL : text);
		bytes[0] = (unsigned char)(base + 4);
		bytes[1] = 0x7F;
		sprintf(text, "%sb $127, %%al", alu_stems[index] == NULL ? "" : alu_stems[index]);
		check_built(bytes, 2, alu_stems[index] == NULL ? NULL : text);
		bytes[0] = (unsigned char)(base + 5);
		bytes[1] = 0x00;
		bytes[2] = 0x01;
		bytes[3] = 0x00;
		bytes[4] = 0x00;
		sprintf(text, "%sl $256, %%eax", alu_stems[index] == NULL ? "" : alu_stems[index]);
		check_built(bytes, 5, alu_stems[index] == NULL ? NULL : text);

		/* With REX.W and with 66 the sizes are 64 and 16 bits. */
		bytes[0] = 0x48;
		bytes[1] = (unsigned char)(base + 5);
		bytes[2] = 0x00;
		bytes[3] = 0x01;
		bytes[4] = 0x00;
		bytes[5] = 0x00;
		sprintf(text, "%sq $256, %%rax", alu_stems[index] == NULL ? "" : alu_stems[index]);
		check_built(bytes, 6, alu_stems[index] == NULL ? NULL : text);
		bytes[0] = 0x66;
		bytes[1] = (unsigned char)(base + 5);
		bytes[2] = 0x34;
		bytes[3] = 0x12;
		sprintf(text, "%sw $4660, %%ax", alu_stems[index] == NULL ? "" : alu_stems[index]);
		check_built(bytes, 4, alu_stems[index] == NULL ? NULL : text);
		bytes[0] = 0x48;
		bytes[1] = (unsigned char)(base + 3);
		bytes[2] = 0xD8;
		sprintf(text, "%sq %%rax, %%rbx", alu_stems[index] == NULL ? "" : alu_stems[index]);
		check_built(bytes, 3, alu_stems[index] == NULL ? NULL : text);
		bytes[0] = 0x66;
		bytes[1] = (unsigned char)(base + 1);
		sprintf(text, "%sw %%bx, %%ax", alu_stems[index] == NULL ? "" : alu_stems[index]);
		check_built(bytes, 3, alu_stems[index] == NULL ? NULL : text);

		/* Lock is taken by the forms with a memory destination (Eb,Gb and Ev,Gv) of every operation but CMP, and by no other form. */
		bytes[0] = 0xF0;
		bytes[1] = (unsigned char)(base + 1);
		bytes[2] = 0x03;
		sprintf(text, "lock %sl %%eax, 0(%%rbx)", alu_stems[index] == NULL ? "" : alu_stems[index]);
		check_built(bytes, 3, (alu_stems[index] == NULL || index == 7) ? NULL : text);
		bytes[1] = (unsigned char)(base + 0);
		sprintf(text, "lock %sb %%al, 0(%%rbx)", alu_stems[index] == NULL ? "" : alu_stems[index]);
		check_built(bytes, 3, (alu_stems[index] == NULL || index == 7) ? NULL : text);
		bytes[1] = (unsigned char)(base + 3);
		check_built(bytes, 3, NULL);
		bytes[1] = (unsigned char)(base + 2);
		check_built(bytes, 3, NULL);
		bytes[1] = (unsigned char)(base + 5);
		bytes[2] = 0x00;
		bytes[3] = 0x01;
		bytes[4] = 0x00;
		bytes[5] = 0x00;
		check_built(bytes, 6, NULL);
	}

	/* Group 1 (80, 81, 83): the operation is the /digit of the ModRM byte. */
	for (digit = 0;
	     digit < 8;
	     digit++) {
		bytes[0] = 0x80;
		bytes[1] = (unsigned char)(0xC0 | (digit << 3));
		bytes[2] = 0x7F;
		sprintf(text, "%sb $127, %%al", group1_stems[digit] == NULL ? "" : group1_stems[digit]);
		check_built(bytes, 3, group1_stems[digit] == NULL ? NULL : text);
		bytes[0] = 0x81;
		bytes[2] = 0x00;
		bytes[3] = 0x01;
		bytes[4] = 0x00;
		bytes[5] = 0x00;
		sprintf(text, "%sl $256, %%eax", group1_stems[digit] == NULL ? "" : group1_stems[digit]);
		check_built(bytes, 6, group1_stems[digit] == NULL ? NULL : text);
		bytes[0] = 0x83;
		bytes[2] = 0xFF;
		sprintf(text, "%sl $-1, %%eax", group1_stems[digit] == NULL ? "" : group1_stems[digit]);
		check_built(bytes, 3, group1_stems[digit] == NULL ? NULL : text);

		/* Lock with a memory operand: every operation but CMP. */
		bytes[0] = 0xF0;
		bytes[1] = 0x83;
		bytes[2] = (unsigned char)(0x03 | (digit << 3));
		bytes[3] = 0xFF;
		sprintf(text, "lock %sl $-1, 0(%%rbx)", group1_stems[digit] == NULL ? "" : group1_stems[digit]);
		check_built(bytes, 4, (group1_stems[digit] == NULL || digit == 7) ? NULL : text);
		bytes[1] = 0x80;
		sprintf(text, "lock %sb $-1, 0(%%rbx)", group1_stems[digit] == NULL ? "" : group1_stems[digit]);
		check_built(bytes, 4, (group1_stems[digit] == NULL || digit == 7) ? NULL : text);
		bytes[1] = 0x81;
		bytes[3] = 0xFF;
		bytes[4] = 0x00;
		bytes[5] = 0x00;
		bytes[6] = 0x00;
		sprintf(text, "lock %sl $255, 0(%%rbx)", group1_stems[digit] == NULL ? "" : group1_stems[digit]);
		check_built(bytes, 7, (group1_stems[digit] == NULL || digit == 7) ? NULL : text);
	}

	/* Group 2: ROL (/0), ROR (/1), RCL (/2), RCR (/3), SHL (/4), SHR (/5), SAR (/7) by Ib (C0, C1), by 1 (D0, D1) and by CL (D2, D3); /6 is not in the subset. */
	for (digit = 0;
	     digit < 8;
	     digit++) {
		bytes[1] = (unsigned char)(0xC0 | (digit << 3));
		bytes[2] = 0x05;
		bytes[0] = 0xC0;
		sprintf(text, "%sb $5, %%al", shift_stems[digit] == NULL ? "" : shift_stems[digit]);
		check_built(bytes, 3, shift_stems[digit] == NULL ? NULL : text);
		bytes[0] = 0xC1;
		sprintf(text, "%sl $5, %%eax", shift_stems[digit] == NULL ? "" : shift_stems[digit]);
		check_built(bytes, 3, shift_stems[digit] == NULL ? NULL : text);
		bytes[0] = 0xD0;
		sprintf(text, "%sb $1, %%al", shift_stems[digit] == NULL ? "" : shift_stems[digit]);
		check_built(bytes, 2, shift_stems[digit] == NULL ? NULL : text);
		bytes[0] = 0xD1;
		sprintf(text, "%sl $1, %%eax", shift_stems[digit] == NULL ? "" : shift_stems[digit]);
		check_built(bytes, 2, shift_stems[digit] == NULL ? NULL : text);
		bytes[0] = 0xD2;
		sprintf(text, "%sb %%cl, %%al", shift_stems[digit] == NULL ? "" : shift_stems[digit]);
		check_built(bytes, 2, shift_stems[digit] == NULL ? NULL : text);
		bytes[0] = 0xD3;
		sprintf(text, "%sl %%cl, %%eax", shift_stems[digit] == NULL ? "" : shift_stems[digit]);
		check_built(bytes, 2, shift_stems[digit] == NULL ? NULL : text);
	}

	/* Group 3 (F6, F7): TEST with an immediate (/0), NOT (/2), NEG (/3), MUL (/4), IMUL (/5); DIV (/6) and IDIV (/7) of 32 and 64 bits only; /1 is reserved. */
	for (digit = 0;
	     digit < 8;
	     digit++) {
		bytes[1] = (unsigned char)(0xC0 | (digit << 3));
		bytes[0] = 0xF6;
		bytes[2] = 0x05;
		sprintf(text, "%sb %s%%al", unary_stems[digit] == NULL ? "" : unary_stems[digit], digit == 0 ? "$5, " : "");
		if (digit >= 6)
			check_built(bytes, digit == 0 ? 3 : 2, NULL);
		else
			check_built(bytes, digit == 0 ? 3 : 2, unary_stems[digit] == NULL ? NULL : text);
		bytes[0] = 0xF7;
		bytes[2] = 0x05;
		bytes[3] = 0x00;
		bytes[4] = 0x00;
		bytes[5] = 0x00;
		sprintf(text, "%sl %s%%eax", unary_stems[digit] == NULL ? "" : unary_stems[digit], digit == 0 ? "$5, " : "");
		check_built(bytes, digit == 0 ? 6 : 2, unary_stems[digit] == NULL ? NULL : text);
	}

	/* Group 5 (FF) takes only the indirect call (/2) and jump (/4); Group 11 (C6, C7) only MOV (/0). */
	for (digit = 0;
	     digit < 8;
	     digit++) {
		bytes[0] = 0xFF;
		bytes[1] = (unsigned char)(0xC0 | (digit << 3));
		check_built(bytes, 2, digit == 2 ? "call *%rax" : digit == 4 ? "jmp *%rax" : NULL);
		bytes[0] = 0xC6;
		bytes[2] = 0x07;
		check_built(bytes, 3, digit == 0 ? "movb $7, %al" : NULL);
		bytes[0] = 0xC7;
		bytes[3] = 0x00;
		bytes[4] = 0x00;
		bytes[5] = 0x00;
		check_built(bytes, 6, digit == 0 ? "movl $7, %eax" : NULL);
	}

	/* The conditions: the jumps of one byte displacement (70 + cc), of four (0F 80 + cc) and the set instructions (0F 90 + cc), and the register of PUSH and POP, MOV with an immediate (B0 + r, B8 + r) with and without REX.B. */
	for (condition = 0;
	     condition < 16;
	     condition++) {
		bytes[0] = (unsigned char)(0x70 + condition);
		bytes[1] = 0x05;
		sprintf(text, "j%s rel(5)", condition_names[condition]);
		check_built(bytes, 2, text);
		bytes[0] = 0x0F;
		bytes[1] = (unsigned char)(0x80 + condition);
		bytes[2] = 0x05;
		bytes[3] = 0x00;
		bytes[4] = 0x00;
		bytes[5] = 0x00;
		sprintf(text, "j%s rel(5)", condition_names[condition]);
		check_built(bytes, 6, text);
		bytes[1] = (unsigned char)(0x90 + condition);
		bytes[2] = 0xC0;
		sprintf(text, "set%s %%al", condition_names[condition]);
		check_built(bytes, 3, text);
	}
	for (number = 0;
	     number < 16;
	     number++) {
		bytes[0] = 0x41;
		bytes[1] = (unsigned char)(0x50 + (number & 7));
		sprintf(text, "pushq %%%s", names64[(number & 7) + 8]);
		check_built(bytes, 2, text);
		bytes[1] = (unsigned char)(0x58 + (number & 7));
		sprintf(text, "popq %%%s", names64[(number & 7) + 8]);
		check_built(bytes, 2, text);
		opcode = 0x50 + (number & 7);
		bytes[0] = (unsigned char)opcode;
		sprintf(text, "pushq %%%s", names64[number & 7]);
		check_built(bytes, 1, text);
		bytes[0] = (unsigned char)(0x58 + (number & 7));
		sprintf(text, "popq %%%s", names64[number & 7]);
		check_built(bytes, 1, text);
		bytes[0] = (unsigned char)(0xB8 + (number & 7));
		bytes[1] = 0x01;
		bytes[2] = 0x00;
		bytes[3] = 0x00;
		bytes[4] = 0x00;
		sprintf(text, "movl $1, %%%s", names32[number & 7]);
		check_built(bytes, 5, text);
		bytes[0] = 0x41;
		bytes[1] = (unsigned char)(0xB8 + (number & 7));
		bytes[2] = 0x01;
		bytes[3] = 0x00;
		bytes[4] = 0x00;
		bytes[5] = 0x00;
		sprintf(text, "movl $1, %%%s", names32[(number & 7) + 8]);
		check_built(bytes, 6, text);
		bytes[0] = (unsigned char)(0xB0 + (number & 7));
		bytes[1] = 0x01;
		if ((number & 7) >= 4) {
			/* Registers 4 to 7 without a REX byte are ah to bh. */
			check_built(bytes, 2, NULL);
		} else {
			sprintf(text, "movb $1, %%%s", names8[number & 7]);
			check_built(bytes, 2, text);
		}
		bytes[0] = 0x40;
		bytes[1] = (unsigned char)(0xB0 + (number & 7));
		bytes[2] = 0x01;
		sprintf(text, "movb $1, %%%s", names8[number & 7]);
		check_built(bytes, 3, text);
		bytes[0] = 0x41;
		sprintf(text, "movb $1, %%%s", names8[(number & 7) + 8]);
		check_built(bytes, 3, text);
	}
}

/* Checks dec prefixes. */
static void
test_dec_prefixes(void)
{
	static const struct dec_vector accepted[] = {
		{ "66 01 D8", "addw %bx, %ax", "66 is the operand size: ADD r/m16,r16" },
		{ "66 F0 01 03", "lock addw %ax, 0(%rbx)", "the prefixes in any order: 66 then F0" },
		{ "F0 66 01 03", "lock addw %ax, 0(%rbx)", "F0 then 66" },
		{ "64 8B 00", "movl %fs:0(%rax), %eax", "FS segment on a memory operand" },
		{ "F0 64 48 01 03", "lock addq %rax, %fs:0(%rbx)", "F0 then 64 then REX" },
		{ "F3 48 0F 2A C0", "cvtsi2ssq %rax, %xmm0", "F3 is the mandatory prefix of CVTSI2SS; REX.W after it" },
		{ "F2 48 0F 2A C0", "cvtsi2sdq %rax, %xmm0", "F2 is the mandatory prefix of CVTSI2SD" },
		{ "66 48 0F 6E C0", "movq %rax, %xmm0", "66 is the mandatory prefix of MOVQ xmm,r/m64" },
		{ "66 0F 2E C1", "ucomisd %xmm1, %xmm0", "66 is the mandatory prefix of UCOMISD" },
		{ "48 01 D8", "addq %rbx, %rax", "REX.W alone" },
		{ "4C 01 C0", "addq %r8, %rax", "REX.W + R" },
		{ "4A 8B 04 00", "movq 0(%rax,%r8,1), %rax", "REX.W + X" },
		{ "49 01 C0", "addq %rax, %r8", "REX.W + B" },
		{ "4F 8B 1C 91", "movq 0(%r9,%r10,4), %r11", "REX.W + R + X + B" },
		{ "40 01 C6", "addl %eax, %esi", "an empty REX byte only selects the byte registers" },
		{ "41 01 C0", "addl %eax, %r8d", "REX.B without W: 32-bit" },
		{ "66 41 01 C0", "addw %ax, %r8w", "66 before REX" },
		{ "66 48 01 D8", NULL, "REX.W with 66 is not written" }
	};
	unsigned index;

	/* The prefixes the subset takes, in the orders the manual allows. */
	for (index = 0;
	     index < ZC_COUNTOF(accepted);
	     index++)
		check_vector(&accepted[index]);

	/* A prefix written twice, F2 with F3, and a prefix after REX are refused. */
	check_refused("66 66 01 D8");
	check_refused("F0 F0 48 01 03");
	check_refused("64 64 8B 00");
	check_refused("F2 F3 90");
	check_refused("F3 F2 90");
	check_refused("48 66 01 D8");
	check_refused("48 F0 01 03");
	check_refused("48 48 01 D8");
	check_refused("F3 F3 90");
	check_refused("F2 F2 0F 58 C1");
	check_refused("F3 F3 0F 58 C1");

	/* Lock needs a memory destination and an instruction that takes it. */
	check_refused("F0 01 D8");
	check_refused("F0 03 03");
	check_refused("F0 39 03");
	check_refused("F0 48 8B 03");
	check_refused("F0 90");
	check_refused("F0 F7 D0");
	check_refused("F0 F7 23");
	check_refused("F0 0F A3 03");
	check_refused("F0 0F BA 23 01");
	check_refused("F0 0F BA E8 01");
	check_refused("F0 D1 03");
	check_refused("F0 0F 44 03");
	check_refused("F0 8D 03");

	/* A segment prefix needs a memory operand, and there is one segment at most. */
	check_refused("26 01 D8");
	check_refused("2E 90");
	check_refused("36 C3");
	check_refused("3E 0F A2");
	check_refused("65 01 D8");
	check_refused("64 65 8B 00");
	check_refused("2E 2E 8B 00");
	check_refused("64 01 D8");
	check_refused("64 90");
	check_refused("64 C3");
	check_refused("64 D9 E0");

	/* MFENCE takes the ModRM byte F0 and no prefix; the other members of its group (LFENCE, SFENCE and the memory forms) are outside the subset. */
	check_refused("0F AE E8");
	check_refused("0F AE F8");
	check_refused("0F AE 00");
	check_refused("0F AE F1");
	check_refused("66 0F AE F0");
	check_refused("F3 0F AE F0");
	check_refused("F0 0F AE F0");
	check_refused("64 0F AE F0");
	check_refused("48 0F AE F0");

	/* The address-size prefix needs a memory operand with a register to show it, once. */
	check_refused("67 01 D8");
	check_refused("67 90");
	check_refused("67 E3 05");
	check_refused("67 D9 E0");
	check_refused("67 8B 04 25 00 00 00 00");
	check_refused("67 67 8B 00");
	check_refused("67 0F AE F0");

	/* The mandatory prefix of another instruction, and one where the instruction takes none. */
	check_refused("F3 01 D8");
	check_refused("F2 01 D8");
	check_refused("F2 C3");
	check_refused("F3 0F BC C1");
	check_refused("F3 0F BD C1");
	check_refused("F3 0F C7 0B");
	check_refused("66 0F C7 0B");
	check_refused("66 0F 28 C1");
	check_refused("66 0F 57 C0");
	check_refused("F3 0F 2E C1");
	check_refused("F2 0F 57 C0");
	check_refused("66 F3 0F 58 C1");
	check_refused("66 F3 0F 2A C0");
	check_refused("66 0F 6E C0");
	check_refused("F3 48 0F 6E C0");

	/* The operand-size prefix where the size is fixed. */
	check_refused("66 8D 00");
	check_refused("66 90");
	check_refused("66 99");
	check_refused("66 50");
	check_refused("66 E8 00 00 00 00");
	check_refused("66 FF D0");
	check_refused("66 88 C1");
	check_refused("66 F7 F9");
	check_refused("66 0F B7 C1");
	check_refused("66 63 C3");
	check_refused("66 0F C8");
	check_refused("66 8F 00");
	check_refused("66 E2 05");
	check_refused("66 0F 05");
	check_refused("66 D9 E0");

	/* REX.W where the instruction has no 64-bit form, and REX.R in a group. */
	check_refused("48 0F 05");
	check_refused("48 00 C3");
	check_refused("48 D9 E0");
	check_refused("48 E8 00 00 00 00");
	check_refused("48 FF D0");
	check_refused("48 50");
	check_refused("48 C3");
	check_refused("48 90");
	check_refused("48 0F 57 C0");
	check_refused("44 83 C0 01");
	check_refused("44 F7 D8");
	check_refused("44 D1 E0");
	check_refused("44 0F BA E0 01");
	check_refused("48 8F 00");
	check_refused("48 66 0F D6 03");
	check_refused("F3 48 0F 7E C1");

	/* The high byte registers, with no REX byte to turn them into spl, bpl, sil and dil. */
	check_refused("00 E0");
	check_refused("88 E0");
	check_refused("8A E1");
	check_refused("B4 01");
	check_refused("80 C4 01");
	check_refused("0F B6 CC");
	check_refused("0F 94 C4");
}

/* Checks dec errors. */
static void
test_dec_errors(void)
{
	static const char *const outside[] = {
		/* Instructions of the manual that the assembler does not know. */
		"F4", "C9", "9C", "9D", "98", "A4", "AA", "9B", "C2 08 00", "CA 08 00", "CB",
		"6A 05", "68 00 01 00 00", "8F 08", "FF 30", "FF 00", "FF 08", "FE C0", "FE C8",
		"F6 F1", "F6 F9", "D1 F0", "C1 F0 01",
		"06", "0E", "16", "1E", "07", "17", "1F", "27", "2F", "37", "3F", "60", "61", "63 C3", "0F 0A", "0F 0C", "82 C0 01", "9A", "D4 0A", "D6", "EA",
		"86 C4", "A0 00 00 00 00 00 00 00 00", "CF", "0F 00 00", "0F 01 D0", "0F 06", "0F 07", "0F 08",
		"0F 0D 00", "0F 18 00", "0F 1F 00", "0F 31", "0F A2", "0F A8", "0F A9", "0F BA 00 01", "0F C7 C8", "0F C7 F0", "0F 38 00 C1",
		"0F 3A 0F C1 01",
		"C4 E1 78 10 C1", "C5 F8 10 C1", "62 F1 7C 48 10 C1", "8E C0", "8C C0", "CD",
		/* The MMX, the packed and the double-precision forms of the SSE opcodes. */
		"0F 10 C1", "66 0F 10 C1", "0F 11 C1", "0F 51 C1", "0F 54 C1", "0F 58 C1", "66 0F 58 C1", "0F 59 C1", "0F 5C C1", "0F 5E C1",
		"0F 6F C1", "66 0F 6F C1", "F3 0F 6F C1", "0F 7E C1", "66 0F 7E C1",
		"F3 0F 2D C0", "F2 0F 2D C0", "0F 2A C0", "66 0F 2A C0", "F3 0F 51 C1", "F2 0F 51 C1",
		/* The x87 forms the subset leaves out, and the escapes the encoder never reads. */
		"D8 00", "D8 D1", "D8 E9", "D8 F9", "D9 C9", "D9 D0", "D9 E1", "D9 E8", "D9 F8", "D9 10",
		"DA 00", "DA C1", "DB 08", "DB C1", "DB E9", "DB F1", "DC 00", "DC C1", "DD 08", "DD C0", "DD E1", "DE C1", "DE 00", "DF 00", "DF E0",
		"DB E1", "DF 20", "DF 30", "DD 20", "DD 30"
	};
	unsigned char *copy;
	unsigned char bytes[INSTRUCTION_SIZE];
	struct x64dec_inst inst;
	unsigned length;
	unsigned cut;
	unsigned index;
	int status;

	/* Every byte string of the list is outside the subset and is refused. */
	for (index = 0;
	     index < ZC_COUNTOF(outside);
	     index++)
		check_refused(outside[index]);

	/* An empty byte string and a missing one are refused without a read. */
	status = x64dec_decode(NULL, 0, &inst);
	CHECK_I64(status, -1);
	copy = (unsigned char *)malloc(1);
	status = x64dec_decode(copy, 0, &inst);
	CHECK_I64(status, -1);
	free(copy);

	/* A prefix with no opcode, a REX byte with no opcode, and an opcode with no ModRM byte are truncated. */
	check_refused("66");
	check_refused("F0");
	check_refused("64");
	check_refused("26");
	check_refused("2E");
	check_refused("36");
	check_refused("3E");
	check_refused("67");
	check_refused("48");
	check_refused("0F");
	check_refused("48 0F");
	check_refused("48 01");
	check_refused("F3 0F");

	/* Every proper prefix of every worked vector is refused, and a read never goes past the bytes (the copy is exactly as long as the part given). */
	for (index = 0;
	     index < ZC_COUNTOF(known_vectors);
	     index++) {
		length = hex_bytes(known_vectors[index].bytes, bytes);
		for (cut = 0;
		     cut < length;
		     cut++) {
			status = decode_exact(bytes, cut, &inst);
			CHECK_I64(status, -1);
		}

		/* The whole vector decodes, and extra bytes after it are not part of it. */
		status = decode_exact(bytes, length, &inst);
		CHECK_I64(status, 0);
		CHECK_U64(inst.length, length);
		bytes[length] = 0x90;
		status = x64dec_decode(bytes, length + 1, &inst);
		CHECK_I64(status, 0);
		CHECK_U64(inst.length, length);
	}

	/* The alternative forms are cut the same way. */
	for (index = 0;
	     index < ZC_COUNTOF(alternative_vectors);
	     index++) {
		if (alternative_vectors[index].text == NULL)
			continue;
		length = hex_bytes(alternative_vectors[index].bytes, bytes);
		for (cut = 0;
		     cut < length;
		     cut++) {
			status = decode_exact(bytes, cut, &inst);
			CHECK_I64(status, -1);
		}
	}
}

/* Checks enc roundtrip random. */
static void
test_enc_roundtrip_random(void)
{
	struct x64_asm_inst inst;
	struct x64_encoded encoded;
	struct x64dec_inst decoded;
	char name[16];
	const char *message;
	unsigned long case_index;
	unsigned index;
	int status;

	/* Seeds the generator with a fixed value so a failing case can be reproduced, and builds the forms from the list of the encoder's documentation. */
	random_state = 0x2545F491UL;
	build_forms();
	CHECK(rt_form_count > 300);

	/* Builds a case from each form in turn until there are 200,000: encode, decode, compare. */
	roundtrip_cases = 0;
	roundtrip_mismatches = 0;
	roundtrip_refused = 0;
	for (case_index = 0;
	     case_index < ROUNDTRIP_CASES + rt_form_count;
	     case_index++)
		run_roundtrip_case(&rt_forms[case_index % rt_form_count]);
	printf("round trip: %lu cases, %lu mismatches, %lu refused by the encoder\n", roundtrip_cases, roundtrip_mismatches, roundtrip_refused);
	CHECK(roundtrip_cases >= ROUNDTRIP_CASES);
	CHECK_U64(roundtrip_mismatches, 0);
	CHECK_U64(roundtrip_refused, 0);

	/* The other names of the conditions decode to the first name of the same code, for the jumps and the set instructions. */
	for (index = 0;
	     index < ZC_COUNTOF(condition_aliases);
	     index++) {
		memset(&inst, 0, sizeof(inst));
		inst.operand_count = 1;
		inst.op[0].kind = X64_OPD_TARGET;
		inst.op[0].expr.symbol = 1;
		sprintf(name, "j%s", condition_aliases[index].alias);
		inst.mnemonic = name;
		status = x64_encode(&inst, &encoded, &message);
		CHECK_I64(status, 0);
		status = decode_exact(encoded.bytes, encoded.length, &decoded);
		CHECK_I64(status, 0);
		sprintf(name, "j%s", condition_names[condition_aliases[index].code]);
		CHECK_STR(decoded.mnemonic, name);

		memset(&inst, 0, sizeof(inst));
		inst.operand_count = 1;
		inst.op[0].kind = X64_OPD_REG;
		inst.op[0].reg = X64_RAX;
		inst.op[0].size = 1;
		sprintf(name, "set%s", condition_aliases[index].alias);
		inst.mnemonic = name;
		status = x64_encode(&inst, &encoded, &message);
		CHECK_I64(status, 0);
		status = decode_exact(encoded.bytes, encoded.length, &decoded);
		CHECK_I64(status, 0);
		sprintf(name, "set%s", condition_names[condition_aliases[index].code]);
		CHECK_STR(decoded.mnemonic, name);
	}

	/* Random byte strings: whatever decodes can be encoded again and decodes to the same instruction. */
	run_random_bytes(RANDOM_BYTE_CASES);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_dec_known_bytes();
	test_dec_alternative_forms();
	test_dec_prefixes();
	test_dec_errors();
	test_enc_roundtrip_random();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_dec");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

/*
 * Parses hex bytes separated by spaces into out: the count.
 */
static unsigned
hex_bytes(
	const char *text,
	unsigned char *out)
{
	unsigned count;
	unsigned value;
	int digit;
	int in_byte;

	/* Reads digit pairs, a space ending a byte. */
	count = 0;
	value = 0;
	in_byte = 0;
	for (;
	     *text != '\0';
	     text++) {
		digit = -1;
		if (*text >= '0' && *text <= '9')
			digit = *text - '0';
		if (*text >= 'A' && *text <= 'F')
			digit = *text - 'A' + 10;
		if (*text >= 'a' && *text <= 'f')
			digit = *text - 'a' + 10;
		if (digit < 0) {
			if (in_byte) {
				out[count++] = (unsigned char)value;
				value = 0;
				in_byte = 0;
			}
			continue;
		}
		value = value * 16 + (unsigned)digit;
		if (in_byte) {
			out[count++] = (unsigned char)value;
			value = 0;
			in_byte = 0;
		} else {
			in_byte = 1;
		}
	}

	/* Succeeded: the number of bytes. */
	return count;
}

/*
 * Decodes from a heap copy exactly length bytes long, so that a read past the end is a fault the sanitizer reports.
 */
static int
decode_exact(
	const unsigned char *bytes,
	size_t length,
	struct x64dec_inst *out)
{
	unsigned char *copy;
	size_t block;
	int status;

	/* Copies the bytes into a block of exactly their size (at least one byte, so the block exists). */
	block = length;
	if (block == 0)
		block = 1;
	copy = (unsigned char *)malloc(block);
	if (copy == NULL) {
		fprintf(stderr, "out of memory\n");
		exit(2);
	}
	if (length != 0)
		memcpy(copy, bytes, length);

	/* Decodes from the copy. */
	status = x64dec_decode(copy, length, out);
	free(copy);

	/* Reports the decoder's answer. */
	return status;
}

/*
 * Writes the text of an operand: AT&T order, a memory operand as segment, displacement, base, index and scale.
 */
static void
format_operand(
	char *buffer,
	const struct x64_asm_operand *operand)
{
	static const char *const segments[7] = { "", "%fs:", "%gs:", "%es:", "%cs:", "%ss:", "%ds:" };
	const char *const *addresses;
	char part[64];
	const char *name;
	unsigned number;

	/* An indirect operand has a star. */
	buffer[0] = '\0';
	if (operand->indirect)
		strcat(buffer, "*");

	/* The text by kind. */
	switch (operand->kind) {
	case X64_OPD_REG:
		if (operand->size == 10) {
			sprintf(part, "%%st(%u)", operand->st_index);
			if (operand->st_index == 0)
				strcpy(part, "%st");
			strcat(buffer, part);
			break;
		}
		if (operand->size == 16) {
			sprintf(part, "%%xmm%u", (unsigned)(operand->reg - X64_XMM0));
			strcat(buffer, part);
			break;
		}
		number = operand->reg - X64_RAX;
		name = names8[number];
		if (operand->size == 2)
			name = names16[number];
		if (operand->size == 4)
			name = names32[number];
		if (operand->size == 8)
			name = names64[number];
		sprintf(part, "%%%s", name);
		strcat(buffer, part);
		break;

	case X64_OPD_IMM:
		sprintf(part, "$%ld", (long)operand->expr.value);
		strcat(buffer, part);
		break;

	case X64_OPD_TARGET:
		sprintf(part, "rel(%ld)", (long)operand->expr.value);
		strcat(buffer, part);
		break;

	case X64_OPD_MEM:
		strcat(buffer, segments[operand->segment]);
		addresses = names64;
		name = "rip";
		if (operand->address_size == 4) {
			addresses = names32;
			name = "eip";
		}
		if (operand->base == X64_RIP) {
			sprintf(part, "%ld(%%%s)", (long)operand->expr.value, name);
			strcat(buffer, part);
			break;
		}
		if (operand->base == CG_REG_NONE && operand->index == CG_REG_NONE) {
			sprintf(part, "%ld", (long)operand->expr.value);
			strcat(buffer, part);
			break;
		}
		sprintf(part, "%ld(", (long)operand->expr.value);
		strcat(buffer, part);
		if (operand->base != CG_REG_NONE) {
			sprintf(part, "%%%s", addresses[operand->base - X64_RAX]);
			strcat(buffer, part);
		}
		if (operand->index != CG_REG_NONE) {
			sprintf(part, ",%%%s,%u", addresses[operand->index - X64_RAX], operand->scale);
			strcat(buffer, part);
		}
		strcat(buffer, ")");
		break;

	default:
		strcat(buffer, "?");
		break;
	}
}

/*
 * Writes the text of a decoded instruction: the lock or repeat prefix, the mnemonic, the operands separated by a comma and a space.
 */
static void
format_instruction(
	char *buffer,
	const struct x64dec_inst *inst)
{
	char part[TEXT_SIZE];
	unsigned index;

	/* The lock and repeat prefixes and the mnemonic. */
	buffer[0] = '\0';
	if (inst->lock)
		strcat(buffer, "lock ");
	if (inst->rep != 0)
		strcat(buffer, "rep ");
	strcat(buffer, inst->mnemonic);

	/* The operands. */
	for (index = 0;
	     index < inst->operand_count;
	     index++) {
		format_operand(part, &inst->op[index]);
		if (index == 0) {
			strcat(buffer, " ");
		} else {
			strcat(buffer, ", ");
		}
		strcat(buffer, part);
	}
}

/*
 * Checks one worked vector: the bytes decode to the text and use all of their length, or (when the text is NULL) are refused.
 */
static void
check_vector(
	const struct dec_vector *vector)
{
	unsigned char bytes[INSTRUCTION_SIZE];
	struct x64dec_inst inst;
	char text[TEXT_SIZE];
	unsigned length;
	int different;
	int status;

	/* Decodes the bytes from an exact copy. */
	length = hex_bytes(vector->bytes, bytes);
	status = decode_exact(bytes, length, &inst);

	/* A vector with no text is one the decoder must refuse. */
	if (vector->text == NULL) {
		if (status != -1)
			printf("not refused: %s (%s)\n", vector->bytes, vector->derivation);
		CHECK_I64(status, -1);
		return;
	}

	/* Otherwise the text and the length are those of the vector. */
	if (status != 0)
		printf("refused: %s (%s)\n", vector->bytes, vector->derivation);
	CHECK_I64(status, 0);
	if (status != 0)
		return;
	format_instruction(text, &inst);
	different = strcmp(text, vector->text);
	if (different != 0)
		printf("bytes %s: %s\n", vector->bytes, vector->derivation);
	CHECK_STR(text, vector->text);
	CHECK_U64(inst.length, length);
}

/*
 * Checks that the bytes are refused.
 */
static void
check_refused(
	const char *bytes)
{
	unsigned char data[INSTRUCTION_SIZE];
	struct x64dec_inst inst;
	unsigned length;
	int status;

	/* Decodes from an exact copy and expects the refusal. */
	length = hex_bytes(bytes, data);
	status = decode_exact(data, length, &inst);
	if (status != -1)
		printf("not refused: %s\n", bytes);
	CHECK_I64(status, -1);
}

/*
 * Checks that bytes decode to text and use all of their length, or (for a NULL text) are refused.
 */
static void
check_built(
	const unsigned char *bytes,
	unsigned length,
	const char *text)
{
	struct x64dec_inst inst;
	char decoded[TEXT_SIZE];
	char hex[64];
	unsigned index;
	int different;
	int status;

	/* Writes the bytes for the message of a failure. */
	hex[0] = '\0';
	for (index = 0;
	     index < length;
	     index++)
		sprintf(hex + strlen(hex), "%02X ", bytes[index]);

	/* Decodes from an exact copy. */
	status = decode_exact(bytes, length, &inst);

	/* A NULL text must be refused. */
	if (text == NULL) {
		if (status != -1)
			printf("not refused: %s\n", hex);
		CHECK_I64(status, -1);
		return;
	}

	/* Otherwise the text and the length are the expected ones. */
	if (status != 0)
		printf("refused: %s(%s)\n", hex, text);
	CHECK_I64(status, 0);
	if (status != 0)
		return;
	format_instruction(decoded, &inst);
	different = strcmp(decoded, text);
	if (different != 0)
		printf("bytes %s: %s, expected %s\n", hex, decoded, text);
	CHECK_STR(decoded, text);
	CHECK_U64(inst.length, length);
}

/*
 * Steps the linear congruential generator (the multiplier and increment of the usual 32-bit generator) and returns its next 32 bits.
 */
static uint32_t
random_next(void)
{
	/* The state advances by a fixed rule, so the whole run is determined by the seed. */
	random_state = random_state * 1664525UL + 1013904223UL;

	/* The new state is the number. */
	return random_state;
}

/*
 * Returns a number below limit (limit at least 1), from the high bits of two steps, which are the better ones.
 */
static uint32_t
random_below(
	uint32_t limit)
{
	uint32_t high;
	uint32_t low;

	/* Combines the high halves of two steps into 32 well-mixed bits. */
	high = random_next() >> 16;
	low = random_next() >> 16;

	/* Reduces to the range. */
	return ((high << 16) | low) % limit;
}

/*
 * Returns a random value in the range of an immediate kind, with the edges of the range and of the narrower forms chosen often.
 */
static int64_t
random_immediate(
	unsigned kind)
{
	static const int64_t edges[] = {
		0, 1, -1, 2, 127, 128, -128, -129, 255, 256, 32767, 32768, -32768, -32769, 65535, 65536,
		0x7FFFFFFFL, 0x80000000L, -0x7FFFFFFFL - 1, 0xFFFFFFFFL, 0x12345678L, -0x12345678L
	};
	int64_t value;
	int64_t low;
	uint64_t span;
	uint32_t choice;
	uint64_t full;

	/* The range of the kind: its lowest value and the number of values. */
	low = 0;
	span = 256;
	switch (kind) {
	case RK_I8:
		low = -128;
		span = 384;
		break;

	case RK_I16:
		low = -32768;
		span = 98304;
		break;

	case RK_I32:
		low = -0x7FFFFFFFL - 1;
		span = 0x180000000UL;
		break;

	case RK_I32S:
		low = -0x7FFFFFFFL - 1;
		span = 0x100000000UL;
		break;

	case RK_I8U:
		low = 0;
		span = 256;
		break;

	case RK_I64:
		low = 0;
		span = 0;
		break;

	default:
		break;
	}

	/* A full 64-bit value: an edge value one time in four, otherwise built from two words. */
	if (span == 0) {
		choice = random_below(4);
		if (choice == 0)
			return edges[random_below(ZC_COUNTOF(edges))];
		full = (uint64_t)random_next() << 32;
		full |= random_next();
		return (int64_t)full;
	}

	/* One in four is an edge value, when it fits the range. */
	choice = random_below(4);
	if (choice == 0) {
		value = edges[random_below(ZC_COUNTOF(edges))];
		if (value >= low && (uint64_t)(value - low) < span)
			return value;
	}

	/* Otherwise uniform over the range. */
	full = (uint64_t)random_next() << 32;
	full |= random_next();
	value = low + (int64_t)(full % span);

	/* The value. */
	return value;
}

/*
 * Fills a general register operand of size bytes with a random one of the sixteen.
 */
static void
random_register(
	struct x64_asm_operand *operand,
	unsigned size)
{
	/* The register file has sixteen registers of each size. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = X64_OPD_REG;
	operand->reg = X64_RAX + random_below(16);
	operand->size = size;
}

/*
 * Fills a memory operand with one of the forms of addressing: base, base and index, index only, RIP-relative and absolute, with a displacement of every size, and sometimes a symbol, a segment or 32-bit registers.
 */
static void
random_memory(
	struct x64_asm_operand *operand,
	int allow_symbol,
	int allow_segment)
{
	static const int64_t displacements[] = {
		0, 1, -1, 8, -8, 127, 128, -128, -129, 255, 256, 4096, 0x7FFFFFFFL, -0x7FFFFFFFL - 1, 0x12345678L, -0x1234L
	};
	uint32_t shape;
	uint32_t pick;
	int64_t value;
	int has_register;

	/* Starts a memory operand with the scale of one the parser gives when there is no index. */
	memset(operand, 0, sizeof(*operand));
	operand->kind = X64_OPD_MEM;
	operand->scale = 1;
	operand->expr.is_constant = 1;

	/* The displacement: an edge value, or a random 32-bit one. */
	pick = random_below(4);
	if (pick != 0) {
		value = displacements[random_below(ZC_COUNTOF(displacements))];
	} else {
		value = (int64_t)(int32_t)random_next();
	}
	operand->expr.value = value;

	/* The form of addressing: a base, a base and an index, an index alone, RIP-relative, or absolute. */
	shape = random_below(10);
	if (shape < 4) {
		operand->base = X64_RAX + random_below(16);
	} else if (shape < 7) {
		/* The index is any register but rsp: the numbers 0 to 14 skip it. */
		operand->base = X64_RAX + random_below(16);
		operand->index = X64_RAX + random_below(15);
		if (operand->index >= X64_RSP)
			operand->index++;
		operand->scale = 1U << random_below(4);
	} else if (shape < 8) {
		/* An index with no base: the displacement is 32 bits. */
		operand->index = X64_RAX + random_below(15);
		if (operand->index >= X64_RSP)
			operand->index++;
		operand->scale = 1U << random_below(4);
	} else if (shape < 9) {
		operand->base = X64_RIP;
	}

	/* A symbol in place of the displacement, which the encoder leaves as a 32-bit field. */
	pick = 1;
	if (allow_symbol)
		pick = random_below(6);
	if (pick == 0) {
		operand->expr.symbol = 1;
		operand->expr.is_constant = 0;
		operand->expr.value = 0;
	}

	/* Now and then the registers of the address are the 32-bit ones; an address without a register does not show its size. */
	pick = random_below(6);
	has_register = 0;
	if (operand->base != CG_REG_NONE || operand->index != CG_REG_NONE)
		has_register = 1;
	if (pick == 0 && has_register)
		operand->address_size = 4;

	/* One of the six segments now and then. */
	pick = 1;
	if (allow_segment)
		pick = random_below(8);
	if (pick == 0)
		operand->segment = X64_SEGMENT_FS + random_below(6);
}

/*
 * Fills the operand of a form's position from its kind; sets *has_symbol when the operand carries a symbol whose field the case patches after encoding.
 */
static void
random_operand(
	struct x64_asm_operand *operand,
	unsigned kind,
	int allow_segment,
	int *has_symbol)
{
	uint32_t pick;

	/* A position the form does not have is left clear. */
	memset(operand, 0, sizeof(*operand));
	*has_symbol = 0;

	/* The operand by kind. */
	switch (kind) {
	case RK_NONE:
		break;

	case RK_R8:
		random_register(operand, 1);
		break;

	case RK_R16:
		random_register(operand, 2);
		break;

	case RK_R32:
		random_register(operand, 4);
		break;

	case RK_R64:
		random_register(operand, 8);
		break;

	case RK_RM8:
	case RK_RM16:
	case RK_RM32:
	case RK_RM64:
		pick = random_below(5);
		if (pick < 2) {
			random_memory(operand, 1, allow_segment);
			*has_symbol = (operand->expr.symbol != 0);
		} else {
			random_register(operand, 1U << (kind - RK_RM8));
		}
		break;

	case RK_M:
		random_memory(operand, 1, allow_segment);
		*has_symbol = (operand->expr.symbol != 0);
		break;

	case RK_X:
		operand->kind = X64_OPD_REG;
		operand->reg = X64_XMM0 + random_below(16);
		operand->size = 16;
		break;

	case RK_XM:
		pick = random_below(5);
		if (pick < 2) {
			random_memory(operand, 1, allow_segment);
			*has_symbol = (operand->expr.symbol != 0);
		} else {
			operand->kind = X64_OPD_REG;
			operand->reg = X64_XMM0 + random_below(16);
			operand->size = 16;
		}
		break;

	case RK_I8:
	case RK_I16:
	case RK_I8U:
		operand->kind = X64_OPD_IMM;
		operand->expr.is_constant = 1;
		operand->expr.value = random_immediate(kind);
		break;

	case RK_I32:
	case RK_I32S:
	case RK_I64:
		operand->kind = X64_OPD_IMM;
		operand->expr.is_constant = 1;
		operand->expr.value = random_immediate(kind);
		pick = random_below(8);
		if (pick == 0) {
			operand->expr.symbol = 1;
			operand->expr.is_constant = 0;
			operand->expr.value = 0;
			*has_symbol = 1;
		}
		break;

	case RK_REL:
	case RK_REL8:
		operand->kind = X64_OPD_TARGET;
		operand->expr.symbol = 1;
		*has_symbol = 1;
		break;

	case RK_CL:
		operand->kind = X64_OPD_REG;
		operand->reg = X64_RCX;
		operand->size = 1;
		break;

	case RK_ST0:
		operand->kind = X64_OPD_REG;
		operand->size = 10;
		break;

	case RK_STI:
		operand->kind = X64_OPD_REG;
		operand->size = 10;
		operand->st_index = random_below(8);
		break;

	case RK_IND:
		pick = random_below(3);
		if (pick == 0) {
			random_memory(operand, 1, allow_segment);
			*has_symbol = (operand->expr.symbol != 0);
		} else {
			random_register(operand, 8);
		}
		operand->indirect = 1;
		break;

	default:
		break;
	}
}

/*
 * Adds a form to the list of the round trip.
 */
static void
add_form(
	const char *mnemonic,
	int lock,
	unsigned kind0,
	unsigned kind1,
	unsigned kind2)
{
	struct rt_form *form;

	/* The list is fixed in size; a form past its end is a mistake in this program. */
	if (rt_form_count >= RT_FORM_MAX) {
		fprintf(stderr, "too many round-trip forms\n");
		exit(2);
	}

	/* Fills the form. */
	form = &rt_forms[rt_form_count++];
	memset(form, 0, sizeof(*form));
	strcpy(form->mnemonic, mnemonic);
	form->lock = lock;
	form->segment_ok = 1;
	form->kinds[0] = kind0;
	form->kinds[1] = kind1;
	form->kinds[2] = kind2;
	form->count = 0;
	if (kind0 != RK_NONE)
		form->count = 1;
	if (kind1 != RK_NONE)
		form->count = 2;
	if (kind2 != RK_NONE)
		form->count = 3;
}

/*
 * Builds the list of the forms: the instructions of the encoder's documentation, each with the operand shapes the manual gives it.
 */
static void
build_forms(void)
{
	static const char suffixes[4] = { 'b', 'w', 'l', 'q' };
	static const char *const alu_names[8] = { "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp" };
	static const char *const shift_names[] = { "shl", "shr", "sar", "rol", "ror", "rcl", "rcr" };
	static const char *const bit_names[] = { "bt", "bts", "btr", "btc" };
	static const char *const plain_names[] = { "ret", "nop", "pause", "syscall", "ud2", "mfence", "int3", "clc", "stc", "cmc" };
	static const char *const loop_names[] = { "loop", "loope", "loopne", "jrcxz" };
	static const char *const sse_names[] = {
		"addss", "addsd", "subss", "subsd", "mulss", "mulsd", "divss", "divsd",
		"ucomiss", "ucomisd", "xorps", "cvtss2sd", "cvtsd2ss"
	};
	static const char *const memory_x87[] = {
		"flds", "fldl", "fldt", "fstps", "fstpl", "fstpt", "fildl", "fildq", "fistpl", "fistpq", "fnstcw", "fldcw", "fnstenv", "fldenv"
	};
	static const char *const extend_names[] = {
		"movsbw", "movsbl", "movsbq", "movswl", "movswq", "movzbw", "movzbl", "movzbq", "movzwl", "movzwq"
	};
	static const unsigned extend_source[] = {
		RK_RM8, RK_RM8, RK_RM8, RK_RM16, RK_RM16, RK_RM8, RK_RM8, RK_RM8, RK_RM16, RK_RM16
	};
	static const unsigned extend_destination[] = {
		RK_R16, RK_R32, RK_R64, RK_R32, RK_R64, RK_R16, RK_R32, RK_R64, RK_R32, RK_R64
	};
	static const unsigned immediate_kind[4] = { RK_I8, RK_I16, RK_I32, RK_I32S };
	char name[16];
	unsigned alu;
	unsigned size;
	unsigned index;
	unsigned condition;
	unsigned cvt;

	/* The two-operand ALU instructions, in the four sizes: register to register or memory, memory to register, immediate to register or memory; and the locked forms of the ones that take lock. */
	rt_form_count = 0;
	for (alu = 0;
	     alu < 8;
	     alu++) {
		for (size = 0;
		     size < 4;
		     size++) {
			sprintf(name, "%s%c", alu_names[alu], suffixes[size]);
			add_form(name, 0, RK_R8 + size, RK_RM8 + size, RK_NONE);
			add_form(name, 0, RK_M, RK_R8 + size, RK_NONE);
			add_form(name, 0, immediate_kind[size], RK_RM8 + size, RK_NONE);
			if (alu != 7) {
				add_form(name, 1, RK_R8 + size, RK_M, RK_NONE);
				add_form(name, 1, immediate_kind[size], RK_M, RK_NONE);
			}
		}
	}

	/* Test and mov in the four sizes. */
	for (size = 0;
	     size < 4;
	     size++) {
		sprintf(name, "test%c", suffixes[size]);
		add_form(name, 0, RK_R8 + size, RK_RM8 + size, RK_NONE);
		add_form(name, 0, immediate_kind[size], RK_RM8 + size, RK_NONE);
		sprintf(name, "mov%c", suffixes[size]);
		add_form(name, 0, RK_R8 + size, RK_RM8 + size, RK_NONE);
		add_form(name, 0, RK_M, RK_R8 + size, RK_NONE);
		add_form(name, 0, immediate_kind[size], RK_RM8 + size, RK_NONE);
	}

	/* Exchange and the atomic read-modify-writes, with and without lock. */
	for (size = 0;
	     size < 4;
	     size++) {
		sprintf(name, "xchg%c", suffixes[size]);
		add_form(name, 0, RK_R8 + size, RK_M, RK_NONE);
		add_form(name, 1, RK_R8 + size, RK_M, RK_NONE);
		sprintf(name, "xadd%c", suffixes[size]);
		add_form(name, 0, RK_R8 + size, RK_M, RK_NONE);
		add_form(name, 1, RK_R8 + size, RK_M, RK_NONE);
		sprintf(name, "cmpxchg%c", suffixes[size]);
		add_form(name, 0, RK_R8 + size, RK_M, RK_NONE);
		add_form(name, 1, RK_R8 + size, RK_M, RK_NONE);
	}

	/* Load effective address (with no segment: the address is not used by an access), unary operations, and the shifts and rotates by a count and by %cl. */
	add_form("leaq", 0, RK_M, RK_R64, RK_NONE);
	rt_forms[rt_form_count - 1].segment_ok = 0;
	add_form("leal", 0, RK_M, RK_R32, RK_NONE);
	rt_forms[rt_form_count - 1].segment_ok = 0;
	for (size = 0;
	     size < 4;
	     size++) {
		sprintf(name, "neg%c", suffixes[size]);
		add_form(name, 0, RK_RM8 + size, RK_NONE, RK_NONE);
		add_form(name, 1, RK_M, RK_NONE, RK_NONE);
		sprintf(name, "not%c", suffixes[size]);
		add_form(name, 0, RK_RM8 + size, RK_NONE, RK_NONE);
		add_form(name, 1, RK_M, RK_NONE, RK_NONE);
		sprintf(name, "mul%c", suffixes[size]);
		add_form(name, 0, RK_RM8 + size, RK_NONE, RK_NONE);
		sprintf(name, "imul%c", suffixes[size]);
		add_form(name, 0, RK_RM8 + size, RK_NONE, RK_NONE);
		for (index = 0;
		     index < ZC_COUNTOF(shift_names);
		     index++) {
			sprintf(name, "%s%c", shift_names[index], suffixes[size]);
			add_form(name, 0, RK_I8U, RK_RM8 + size, RK_NONE);
			add_form(name, 0, RK_CL, RK_RM8 + size, RK_NONE);
		}
	}

	/* The instructions with no byte form: double shifts, the bit tests and searches, the conditional moves. */
	for (size = 1;
	     size < 4;
	     size++) {
		sprintf(name, "shld%c", suffixes[size]);
		add_form(name, 0, RK_I8U, RK_R8 + size, RK_RM8 + size);
		add_form(name, 0, RK_CL, RK_R8 + size, RK_RM8 + size);
		sprintf(name, "shrd%c", suffixes[size]);
		add_form(name, 0, RK_I8U, RK_R8 + size, RK_RM8 + size);
		add_form(name, 0, RK_CL, RK_R8 + size, RK_RM8 + size);
		sprintf(name, "bsf%c", suffixes[size]);
		add_form(name, 0, RK_RM8 + size, RK_R8 + size, RK_NONE);
		sprintf(name, "bsr%c", suffixes[size]);
		add_form(name, 0, RK_RM8 + size, RK_R8 + size, RK_NONE);
		for (index = 0;
		     index < ZC_COUNTOF(bit_names);
		     index++) {
			sprintf(name, "%s%c", bit_names[index], suffixes[size]);
			add_form(name, 0, RK_R8 + size, RK_RM8 + size, RK_NONE);
			add_form(name, 0, RK_I8U, RK_RM8 + size, RK_NONE);
			if (index != 0) {
				add_form(name, 1, RK_R8 + size, RK_M, RK_NONE);
				add_form(name, 1, RK_I8U, RK_M, RK_NONE);
			}
		}
		for (condition = 0;
		     condition < 16;
		     condition++) {
			sprintf(name, "cmov%s%c", condition_names[condition], suffixes[size]);
			add_form(name, 0, RK_RM8 + size, RK_R8 + size, RK_NONE);
		}
	}

	/* Division, multiplication, sign extension of the accumulator. */
	add_form("idivl", 0, RK_RM32, RK_NONE, RK_NONE);
	add_form("idivq", 0, RK_RM64, RK_NONE, RK_NONE);
	add_form("divl", 0, RK_RM32, RK_NONE, RK_NONE);
	add_form("divq", 0, RK_RM64, RK_NONE, RK_NONE);
	add_form("cltd", 0, RK_NONE, RK_NONE, RK_NONE);
	add_form("cqto", 0, RK_NONE, RK_NONE, RK_NONE);
	add_form("imulw", 0, RK_RM16, RK_R16, RK_NONE);
	add_form("imull", 0, RK_RM32, RK_R32, RK_NONE);
	add_form("imulq", 0, RK_RM64, RK_R64, RK_NONE);
	add_form("imulw", 0, RK_I16, RK_RM16, RK_R16);
	add_form("imull", 0, RK_I32S, RK_RM32, RK_R32);
	add_form("imulq", 0, RK_I32S, RK_RM64, RK_R64);

	/* The byte swap, and the compare and exchange of a pair of registers. */
	add_form("bswapl", 0, RK_R32, RK_NONE, RK_NONE);
	add_form("bswapq", 0, RK_R64, RK_NONE, RK_NONE);
	add_form("cmpxchg8b", 0, RK_M, RK_NONE, RK_NONE);
	add_form("cmpxchg8b", 1, RK_M, RK_NONE, RK_NONE);
	add_form("cmpxchg16b", 0, RK_M, RK_NONE, RK_NONE);
	add_form("cmpxchg16b", 1, RK_M, RK_NONE, RK_NONE);

	/* Extensions, push and pop, the 64-bit immediate move and the moves of a quadword between the register files and within the vector registers. */
	for (index = 0;
	     index < ZC_COUNTOF(extend_names);
	     index++)
		add_form(extend_names[index], 0, extend_source[index], extend_destination[index], RK_NONE);
	add_form("movslq", 0, RK_RM32, RK_R64, RK_NONE);
	add_form("pushq", 0, RK_R64, RK_NONE, RK_NONE);
	add_form("popq", 0, RK_RM64, RK_NONE, RK_NONE);
	add_form("movabsq", 0, RK_I64, RK_R64, RK_NONE);
	add_form("movq", 0, RK_X, RK_RM64, RK_NONE);
	add_form("movq", 0, RK_RM64, RK_X, RK_NONE);
	add_form("movq", 0, RK_X, RK_X, RK_NONE);

	/* Jumps and calls, the conditional jumps and the set instructions of the sixteen conditions. */
	add_form("jmp", 0, RK_REL, RK_NONE, RK_NONE);
	add_form("jmp", 0, RK_IND, RK_NONE, RK_NONE);
	add_form("call", 0, RK_REL, RK_NONE, RK_NONE);
	add_form("call", 0, RK_IND, RK_NONE, RK_NONE);
	for (condition = 0;
	     condition < 16;
	     condition++) {
		sprintf(name, "j%s", condition_names[condition]);
		add_form(name, 0, RK_REL, RK_NONE, RK_NONE);
		sprintf(name, "set%s", condition_names[condition]);
		add_form(name, 0, RK_RM8, RK_NONE, RK_NONE);
	}

	/* The loops, whose displacement is one byte. */
	for (index = 0;
	     index < ZC_COUNTOF(loop_names);
	     index++)
		add_form(loop_names[index], 0, RK_REL8, RK_NONE, RK_NONE);

	/* The instructions with no operand, and int. */
	for (index = 0;
	     index < ZC_COUNTOF(plain_names);
	     index++)
		add_form(plain_names[index], 0, RK_NONE, RK_NONE, RK_NONE);
	add_form("int", 0, RK_I8U, RK_NONE, RK_NONE);

	/* Scalar floating point: loads and stores, arithmetic, comparison, conversion. */
	add_form("movss", 0, RK_XM, RK_X, RK_NONE);
	add_form("movss", 0, RK_X, RK_M, RK_NONE);
	add_form("movsd", 0, RK_XM, RK_X, RK_NONE);
	add_form("movsd", 0, RK_X, RK_M, RK_NONE);
	add_form("movaps", 0, RK_XM, RK_X, RK_NONE);
	add_form("movaps", 0, RK_X, RK_M, RK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(sse_names);
	     index++)
		add_form(sse_names[index], 0, RK_XM, RK_X, RK_NONE);
	add_form("cvtsi2ssl", 0, RK_RM32, RK_X, RK_NONE);
	add_form("cvtsi2ssq", 0, RK_RM64, RK_X, RK_NONE);
	add_form("cvtsi2sdl", 0, RK_RM32, RK_X, RK_NONE);
	add_form("cvtsi2sdq", 0, RK_RM64, RK_X, RK_NONE);
	for (cvt = 0;
	     cvt < 2;
	     cvt++) {
		sprintf(name, "cvtt%s2sil", cvt == 0 ? "ss" : "sd");
		add_form(name, 0, RK_XM, RK_R32, RK_NONE);
		sprintf(name, "cvtt%s2siq", cvt == 0 ? "ss" : "sd");
		add_form(name, 0, RK_XM, RK_R64, RK_NONE);
	}

	/* x87: the memory forms, the stack register forms and the one with no operand. */
	for (index = 0;
	     index < ZC_COUNTOF(memory_x87);
	     index++)
		add_form(memory_x87[index], 0, RK_M, RK_NONE, RK_NONE);
	add_form("fadd", 0, RK_STI, RK_ST0, RK_NONE);
	add_form("fsub", 0, RK_STI, RK_ST0, RK_NONE);
	add_form("fmul", 0, RK_STI, RK_ST0, RK_NONE);
	add_form("fdiv", 0, RK_STI, RK_ST0, RK_NONE);
	add_form("fucomip", 0, RK_STI, RK_ST0, RK_NONE);
	add_form("fstp", 0, RK_STI, RK_NONE, RK_NONE);
	add_form("fld", 0, RK_STI, RK_NONE, RK_NONE);
	add_form("fchs", 0, RK_NONE, RK_NONE, RK_NONE);
	add_form("fnclex", 0, RK_NONE, RK_NONE, RK_NONE);
}

/*
 * Tells whether a decoded operand is the one the case built.  For an immediate the comparison covers only the bits of the field the kind names (the sign-extended form of the same bits is the same value).
 */
static int
operands_equal(
	const struct x64_asm_operand *expected,
	const struct x64_asm_operand *actual,
	unsigned kind)
{
	uint64_t mask;
	uint64_t difference;

	/* The operands of one kind. */
	if (expected->kind != actual->kind)
		return 0;

	/* A register or a stack register: which one, and its size. */
	if (expected->kind == X64_OPD_REG) {
		if (expected->reg != actual->reg)
			return 0;
		if (expected->size != actual->size)
			return 0;
		if (expected->st_index != actual->st_index)
			return 0;
		if (expected->indirect != actual->indirect)
			return 0;
		return 1;
	}

	/* A memory operand: every field of the addressing, and the displacement. */
	if (expected->kind == X64_OPD_MEM) {
		if (expected->base != actual->base)
			return 0;
		if (expected->index != actual->index)
			return 0;
		if (expected->scale != actual->scale)
			return 0;
		if (expected->address_size != actual->address_size)
			return 0;
		if (expected->segment != actual->segment)
			return 0;
		if (expected->indirect != actual->indirect)
			return 0;
		if (expected->expr.value != actual->expr.value)
			return 0;
		return 1;
	}

	/* A branch target: the displacement. */
	if (expected->kind == X64_OPD_TARGET) {
		if (expected->expr.value != actual->expr.value)
			return 0;
		return 1;
	}

	/* An immediate: the bits of the field. */
	mask = 0xFFFFFFFFFFFFFFFFUL;
	if (kind == RK_I8)
		mask = 0xFFUL;
	if (kind == RK_I16)
		mask = 0xFFFFUL;
	if (kind == RK_I32)
		mask = 0xFFFFFFFFUL;
	difference = (uint64_t)expected->expr.value ^ (uint64_t)actual->expr.value;
	if ((difference & mask) != 0)
		return 0;

	/* Succeeded: the operands are the same. */
	return 1;
}

/*
 * Runs one case of the round trip: builds an instruction of the form with random operands, encodes it, patches the fields the encoder left for a symbol with random values, decodes the bytes and compares.
 */
static void
run_roundtrip_case(
	const struct rt_form *form)
{
	struct x64_asm_inst inst;
	struct x64_asm_inst expected;
	struct x64_encoded encoded;
	struct x64dec_inst decoded;
	const char *message;
	char bytes_text[64];
	char decoded_text[TEXT_SIZE];
	int has_symbol[3];
	int memory_symbol;
	int immediate_symbol;
	unsigned operand_index;
	unsigned fixup_index;
	unsigned field_size;
	unsigned byte_index;
	uint64_t field;
	int64_t value;
	int owner;
	int mismatch;
	int different;
	int equal;
	int status;

	/* Builds the instruction. */
	memset(&inst, 0, sizeof(inst));
	memset(has_symbol, 0, sizeof(has_symbol));
	inst.mnemonic = form->mnemonic;
	inst.lock = form->lock;
	inst.operand_count = form->count;
	for (operand_index = 0;
	     operand_index < form->count;
	     operand_index++)
		random_operand(&inst.op[operand_index], form->kinds[operand_index], form->segment_ok, &has_symbol[operand_index]);

	/* Encodes it; a refusal means the form list and the encoder disagree. */
	status = x64_encode(&inst, &encoded, &message);
	if (status != 0) {
		roundtrip_refused++;
		if (roundtrip_refused <= 10)
			printf("encoder refused %s with kinds %u %u %u: %s\n", form->mnemonic, form->kinds[0], form->kinds[1], form->kinds[2], message);
		return;
	}
	roundtrip_cases++;

	/* Finds which operand each field the encoder left open belongs to: the first is the memory operand's or the target's when there is one, then the immediate's. */
	expected = inst;
	memory_symbol = -1;
	immediate_symbol = -1;
	for (operand_index = 0;
	     operand_index < form->count;
	     operand_index++) {
		if (!has_symbol[operand_index])
			continue;
		if (inst.op[operand_index].kind == X64_OPD_IMM) {
			immediate_symbol = (int)operand_index;
		} else {
			memory_symbol = (int)operand_index;
		}
	}

	/* Fills each open field with a random value, as a linker would, and expects the decoder to read that value back. */
	for (fixup_index = 0;
	     fixup_index < encoded.fixup_count;
	     fixup_index++) {
		owner = memory_symbol;
		if (memory_symbol < 0 || fixup_index == 1)
			owner = immediate_symbol;
		field_size = encoded.fixups[fixup_index].size;
		field = (uint64_t)random_next();
		if (field_size == 8)
			field = (field << 32) | random_next();
		for (byte_index = 0;
		     byte_index < field_size;
		     byte_index++)
			encoded.bytes[encoded.fixups[fixup_index].offset + byte_index] = (unsigned char)(field >> (8 * byte_index));
		value = (int64_t)(int32_t)(uint32_t)field;
		if (field_size == 1)
			value = (int64_t)(int8_t)(uint8_t)field;
		if (field_size == 8)
			value = (int64_t)field;
		if (owner >= 0) {
			expected.op[owner].expr.symbol = 0;
			expected.op[owner].expr.is_constant = 1;
			expected.op[owner].expr.value = value;
		}
	}

	/* Decodes the bytes from an exact copy. */
	status = decode_exact(encoded.bytes, encoded.length, &decoded);
	mismatch = 0;
	if (status != 0)
		mismatch = 1;

	/* The mnemonic, the lock prefix, the length and the operand count. */
	different = 0;
	if (status == 0)
		different = strcmp(decoded.mnemonic, form->mnemonic);
	if (!mismatch && different != 0)
		mismatch = 2;
	if (!mismatch && decoded.lock != form->lock)
		mismatch = 3;
	if (!mismatch && decoded.length != encoded.length)
		mismatch = 4;
	if (!mismatch && decoded.operand_count != form->count)
		mismatch = 5;

	/* Each operand. */
	for (operand_index = 0;
	     !mismatch && operand_index < form->count;
	     operand_index++) {
		equal = operands_equal(&expected.op[operand_index], &decoded.op[operand_index], form->kinds[operand_index]);
		if (!equal)
			mismatch = 6 + (int)operand_index;
	}
	if (!mismatch)
		return;

	/* A mismatch is counted and the first few are shown with their bytes. */
	roundtrip_mismatches++;
	if (roundtrip_mismatches > 10)
		return;
	bytes_text[0] = '\0';
	for (byte_index = 0;
	     byte_index < encoded.length;
	     byte_index++)
		sprintf(bytes_text + strlen(bytes_text), "%02X ", encoded.bytes[byte_index]);
	decoded_text[0] = '\0';
	if (status == 0)
		format_instruction(decoded_text, &decoded);
	printf("mismatch %d: %s kinds %u %u %u: %s-> %s\n", mismatch, form->mnemonic, form->kinds[0], form->kinds[1], form->kinds[2], bytes_text, decoded_text);
}

/*
 * Decodes random byte strings (prefixes, REX, an opcode of either map or an x87 escape, then random bytes).  A string that decodes is encoded again, its branch fields filled, and must decode to the same instruction.
 */
static void
run_random_bytes(
	unsigned long count)
{
	static const unsigned char prefixes[] = { 0xF0, 0xF2, 0xF3, 0x66, 0x67, 0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65 };
	unsigned char bytes[INSTRUCTION_SIZE];
	struct x64dec_inst first;
	struct x64dec_inst second;
	struct x64_asm_inst inst;
	struct x64_encoded encoded;
	char text[TEXT_SIZE];
	const char *message;
	unsigned long case_index;
	unsigned long decoded_count;
	unsigned long refused_by_encoder;
	unsigned long different;
	unsigned length;
	unsigned prefix_count;
	unsigned index;
	unsigned fixup_index;
	uint32_t pick;
	uint64_t value;
	int different_name;
	int equal;
	int status;
	int same;

	/* Counts what decodes, and what the encoder or the second decode disagree with. */
	decoded_count = 0;
	refused_by_encoder = 0;
	different = 0;

	/* Builds each string from random pieces and decodes it. */
	for (case_index = 0;
	     case_index < count;
	     case_index++) {
		/* Zero to two of the legacy prefixes. */
		memset(bytes, 0, sizeof(bytes));
		length = 0;
		prefix_count = random_below(4);
		if (prefix_count > 2)
			prefix_count = 0;
		for (index = 0;
		     index < prefix_count;
		     index++) {
			pick = random_below(ZC_COUNTOF(prefixes));
			bytes[length++] = prefixes[pick];
		}

		/* Maybe a REX byte, then an opcode of the one-byte map, the two-byte map or an x87 escape. */
		pick = random_below(2);
		if (pick == 0)
			bytes[length++] = (unsigned char)(0x40 + random_below(16));
		pick = random_below(20);
		if (pick < 9) {
			bytes[length++] = (unsigned char)random_below(256);
		} else if (pick < 18) {
			bytes[length++] = 0x0F;
			bytes[length++] = (unsigned char)random_below(256);
		} else {
			bytes[length++] = (unsigned char)(0xD8 + random_below(8));
		}

		/* Then random bytes, with the small and the boundary values chosen often. */
		while (length < 14) {
			pick = random_below(8);
			if (pick == 0)
				bytes[length++] = 0x00;
			else if (pick == 1)
				bytes[length++] = 0xFF;
			else if (pick == 2)
				bytes[length++] = 0x24;
			else if (pick == 3)
				bytes[length++] = 0xC0;
			else
				bytes[length++] = (unsigned char)random_below(256);
		}

		/* Decodes from an exact copy of the 14 bytes; a string the decoder refuses is not a case. */
		status = decode_exact(bytes, 14, &first);
		if (status != 0)
			continue;
		decoded_count++;

		/* Builds the instruction the decoder returned and encodes it again. */
		memset(&inst, 0, sizeof(inst));
		inst.mnemonic = first.mnemonic;
		inst.lock = first.lock;
		inst.rep = (unsigned char)first.rep;
		inst.operand_count = first.operand_count;
		for (index = 0;
		     index < first.operand_count;
		     index++)
			inst.op[index] = first.op[index];
		status = x64_encode(&inst, &encoded, &message);
		if (status != 0) {
			refused_by_encoder++;
			if (refused_by_encoder <= 10) {
				format_instruction(text, &first);
				printf("encoder refused the decoded %s: %s\n", text, message);
			}
			continue;
		}

		/* A branch target is always a field the encoder leaves open: it is filled with the displacement that was read. */
		for (fixup_index = 0;
		     fixup_index < encoded.fixup_count;
		     fixup_index++) {
			value = (uint64_t)first.op[0].expr.value;
			for (index = 0;
			     index < encoded.fixups[fixup_index].size;
			     index++)
				encoded.bytes[encoded.fixups[fixup_index].offset + index] = (unsigned char)(value >> (8 * index));
		}

		/* Decodes the bytes of the encoder and compares with the first decode. */
		status = decode_exact(encoded.bytes, encoded.length, &second);
		same = (status == 0);
		different_name = 0;
		if (same)
			different_name = strcmp(first.mnemonic, second.mnemonic);
		if (different_name != 0)
			same = 0;
		if (same && first.lock != second.lock)
			same = 0;
		if (same && first.rep != second.rep)
			same = 0;
		if (same && first.operand_count != second.operand_count)
			same = 0;
		for (index = 0;
		     same && index < first.operand_count;
		     index++) {
			equal = operands_equal(&first.op[index], &second.op[index], RK_I64);
			if (!equal)
				same = 0;
		}
		/*
		 * An exchange with the accumulator is encoded short: its operands swap,
		 * and one with itself is a nop, except the 32-bit one, which clears the
		 * upper half of rax.
		 */
		if (!same && status == 0 && strncmp(first.mnemonic, "xchg", 4) == 0 && first.lock == second.lock && first.operand_count == 2) {
			if (strcmp(second.mnemonic, first.mnemonic) == 0 && second.operand_count == 2 &&
			    operands_equal(&first.op[0], &second.op[1], RK_I64) && operands_equal(&first.op[1], &second.op[0], RK_I64))
				same = 1;
			if (strcmp(second.mnemonic, "nop") == 0 && second.operand_count == 0 && strcmp(first.mnemonic, "xchgl") != 0 &&
			    operands_equal(&first.op[0], &first.op[1], RK_I64))
				same = 1;
		}
		if (same)
			continue;

		/* A difference is counted and the first few are shown. */
		different++;
		if (different <= 10) {
			format_instruction(text, &first);
			printf("decode again differs for %s\n", text);
		}
	}

	/* Reports and checks: there must be many strings that decode, and every one of them goes round. */
	printf("random bytes: %lu strings, %lu decoded, %lu refused by the encoder, %lu decoded differently the second time\n", count, decoded_count, refused_by_encoder, different);
	CHECK(decoded_count > count / 20);
	CHECK_U64(refused_by_encoder, 0);
	CHECK_U64(different, 0);
}
