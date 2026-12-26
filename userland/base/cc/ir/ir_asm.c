/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registers and the constraint letters of an inline assembly statement,
 * one table for each target.
 *
 * The front end checks the statement against the table of the target, and
 * the IR verifier checks the IR of the statement against the same table, so
 * what one accepts the other accepts.  Another target adds a table of its
 * own and a line in ir_asm_target_of.
 *
 * Values referenced: GCC 14 manual, Extended-Asm.html: Simple Constraints
 * (r, m, i, n, g and the digits), Machine Constraints (the x86 letters a, b,
 * c, d, S, D, q, Q and x and the constant letters I, J, K, L, M, N, O, e and
 * Z; the RISC-V letter f and the constant letters I, J and K; the AArch64
 * letter w and the constant letters I, J, K, L, M, N and Z) and Generic
 * Operand Modifiers (the modifier c), AArch64 Operand Modifiers (w, x, b, h,
 * s, d, q); the x86-64 System V psABI, the RISC-V psABI and AAPCS64
 * (General-purpose Registers, SIMD and Floating-Point Registers: the names of
 * the registers).
 */

#include <string.h>

#include "ir/ir.h"

/* The legacy registers, r8 to r15 and the vector registers (xmm and ymm) of x86_64, with the spellings a clobber may use. */
static const struct ir_asm_spelling x86_64_spellings[] = {
	/* The legacy registers, in every size they are written in. */
	{ "rax", "rax", IR_ASM_FREE },
	{ "eax", "rax", IR_ASM_FREE },
	{ "ax", "rax", IR_ASM_FREE },
	{ "al", "rax", IR_ASM_FREE },
	{ "ah", "rax", IR_ASM_FREE },
	{ "rbx", "rbx", IR_ASM_FREE },
	{ "ebx", "rbx", IR_ASM_FREE },
	{ "bx", "rbx", IR_ASM_FREE },
	{ "bl", "rbx", IR_ASM_FREE },
	{ "bh", "rbx", IR_ASM_FREE },
	{ "rcx", "rcx", IR_ASM_FREE },
	{ "ecx", "rcx", IR_ASM_FREE },
	{ "cx", "rcx", IR_ASM_FREE },
	{ "cl", "rcx", IR_ASM_FREE },
	{ "ch", "rcx", IR_ASM_FREE },
	{ "rdx", "rdx", IR_ASM_FREE },
	{ "edx", "rdx", IR_ASM_FREE },
	{ "dx", "rdx", IR_ASM_FREE },
	{ "dl", "rdx", IR_ASM_FREE },
	{ "dh", "rdx", IR_ASM_FREE },
	{ "rsi", "rsi", IR_ASM_FREE },
	{ "esi", "rsi", IR_ASM_FREE },
	{ "si", "rsi", IR_ASM_FREE },
	{ "sil", "rsi", IR_ASM_FREE },
	{ "rdi", "rdi", IR_ASM_FREE },
	{ "edi", "rdi", IR_ASM_FREE },
	{ "di", "rdi", IR_ASM_FREE },
	{ "dil", "rdi", IR_ASM_FREE },

	/* r8 to r15, alone and with the suffix of a size. */
	{ "r8", "r8", IR_ASM_FREE },
	{ "r8d", "r8", IR_ASM_FREE },
	{ "r8w", "r8", IR_ASM_FREE },
	{ "r8b", "r8", IR_ASM_FREE },
	{ "r9", "r9", IR_ASM_FREE },
	{ "r9d", "r9", IR_ASM_FREE },
	{ "r9w", "r9", IR_ASM_FREE },
	{ "r9b", "r9", IR_ASM_FREE },
	{ "r10", "r10", IR_ASM_FREE },
	{ "r10d", "r10", IR_ASM_FREE },
	{ "r10w", "r10", IR_ASM_FREE },
	{ "r10b", "r10", IR_ASM_FREE },
	{ "r11", "r11", IR_ASM_FREE },
	{ "r11d", "r11", IR_ASM_FREE },
	{ "r11w", "r11", IR_ASM_FREE },
	{ "r11b", "r11", IR_ASM_FREE },
	{ "r12", "r12", IR_ASM_FREE },
	{ "r12d", "r12", IR_ASM_FREE },
	{ "r12w", "r12", IR_ASM_FREE },
	{ "r12b", "r12", IR_ASM_FREE },
	{ "r13", "r13", IR_ASM_FREE },
	{ "r13d", "r13", IR_ASM_FREE },
	{ "r13w", "r13", IR_ASM_FREE },
	{ "r13b", "r13", IR_ASM_FREE },
	{ "r14", "r14", IR_ASM_FREE },
	{ "r14d", "r14", IR_ASM_FREE },
	{ "r14w", "r14", IR_ASM_FREE },
	{ "r14b", "r14", IR_ASM_FREE },
	{ "r15", "r15", IR_ASM_FREE },
	{ "r15d", "r15", IR_ASM_FREE },
	{ "r15w", "r15", IR_ASM_FREE },
	{ "r15b", "r15", IR_ASM_FREE },

	/* The vector registers. */
	{ "xmm0", "xmm0", IR_ASM_FREE },
	{ "xmm1", "xmm1", IR_ASM_FREE },
	{ "xmm2", "xmm2", IR_ASM_FREE },
	{ "xmm3", "xmm3", IR_ASM_FREE },
	{ "xmm4", "xmm4", IR_ASM_FREE },
	{ "xmm5", "xmm5", IR_ASM_FREE },
	{ "xmm6", "xmm6", IR_ASM_FREE },
	{ "xmm7", "xmm7", IR_ASM_FREE },
	{ "xmm8", "xmm8", IR_ASM_FREE },
	{ "xmm9", "xmm9", IR_ASM_FREE },
	{ "xmm10", "xmm10", IR_ASM_FREE },
	{ "xmm11", "xmm11", IR_ASM_FREE },
	{ "xmm12", "xmm12", IR_ASM_FREE },
	{ "xmm13", "xmm13", IR_ASM_FREE },
	{ "xmm14", "xmm14", IR_ASM_FREE },
	{ "xmm15", "xmm15", IR_ASM_FREE },

	/*
	 * The 256-bit names of the same registers.  The code generator keeps no
	 * value in the upper half, so a clobber of ymmN is a clobber of xmmN.
	 */
	{ "ymm0", "xmm0", IR_ASM_FREE },
	{ "ymm1", "xmm1", IR_ASM_FREE },
	{ "ymm2", "xmm2", IR_ASM_FREE },
	{ "ymm3", "xmm3", IR_ASM_FREE },
	{ "ymm4", "xmm4", IR_ASM_FREE },
	{ "ymm5", "xmm5", IR_ASM_FREE },
	{ "ymm6", "xmm6", IR_ASM_FREE },
	{ "ymm7", "xmm7", IR_ASM_FREE },
	{ "ymm8", "xmm8", IR_ASM_FREE },
	{ "ymm9", "xmm9", IR_ASM_FREE },
	{ "ymm10", "xmm10", IR_ASM_FREE },
	{ "ymm11", "xmm11", IR_ASM_FREE },
	{ "ymm12", "xmm12", IR_ASM_FREE },
	{ "ymm13", "xmm13", IR_ASM_FREE },
	{ "ymm14", "xmm14", IR_ASM_FREE },
	{ "ymm15", "xmm15", IR_ASM_FREE },

	/* The stack pointer, the frame pointer and the instruction pointer: a clobber cannot name them. */
	{ "rsp", "rsp", IR_ASM_RESERVED_STACK },
	{ "esp", "esp", IR_ASM_RESERVED_STACK },
	{ "sp", "sp", IR_ASM_RESERVED_STACK },
	{ "spl", "spl", IR_ASM_RESERVED_STACK },
	{ "rbp", "rbp", IR_ASM_RESERVED_STACK },
	{ "ebp", "ebp", IR_ASM_RESERVED_STACK },
	{ "bp", "bp", IR_ASM_RESERVED_STACK },
	{ "bpl", "bpl", IR_ASM_RESERVED_STACK },
	{ "rip", "rip", IR_ASM_RESERVED_STACK },
	{ NULL, NULL, 0 }
};

/* The registers the letters a, b, c, d, S and D fix, in the order of the letters. */
static const char *const x86_64_fixed_names[] = {
	"rax", "rbx", "rcx", "rdx", "rsi", "rdi"
};

/*
 * The general registers of i386, with the spellings a clobber may use.  esp
 * and ebp hold the stack and the frame.  esi and edi are the scratch
 * registers of spill code, which only lives inside one instruction, so an
 * asm statement may clobber them; the code generator saves them in the
 * prologue of a function that does.
 */
static const struct ir_asm_spelling i386_spellings[] = {
	{ "eax", "eax", IR_ASM_FREE },
	{ "ax", "eax", IR_ASM_FREE },
	{ "al", "eax", IR_ASM_FREE },
	{ "ah", "eax", IR_ASM_FREE },
	{ "ebx", "ebx", IR_ASM_FREE },
	{ "bx", "ebx", IR_ASM_FREE },
	{ "bl", "ebx", IR_ASM_FREE },
	{ "bh", "ebx", IR_ASM_FREE },
	{ "ecx", "ecx", IR_ASM_FREE },
	{ "cx", "ecx", IR_ASM_FREE },
	{ "cl", "ecx", IR_ASM_FREE },
	{ "ch", "ecx", IR_ASM_FREE },
	{ "edx", "edx", IR_ASM_FREE },
	{ "dx", "edx", IR_ASM_FREE },
	{ "dl", "edx", IR_ASM_FREE },
	{ "dh", "edx", IR_ASM_FREE },
	{ "esi", "esi", IR_ASM_FREE },
	{ "si", "esi", IR_ASM_FREE },
	{ "edi", "edi", IR_ASM_FREE },
	{ "di", "edi", IR_ASM_FREE },

	/* The stack pointer and the frame pointer: a clobber cannot name them. */
	{ "esp", "esp", IR_ASM_RESERVED_STACK },
	{ "sp", "esp", IR_ASM_RESERVED_STACK },
	{ "ebp", "ebp", IR_ASM_RESERVED_STACK },
	{ "bp", "ebp", IR_ASM_RESERVED_STACK },
	{ NULL, NULL, 0 }
};

/* The registers the letters a, b, c, d, S and D fix on i386, in the order of the letters. */
static const char *const i386_fixed_names[] = {
	"eax", "ebx", "ecx", "edx", "esi", "edi"
};

/*
 * The registers of RISC-V, by the names of the psABI: the integer registers
 * zero to t6 (x0 to x31) and the floating-point registers ft0 to ft11 (f0
 * to f31).  zero, gp and tp are the compiler's, sp and s0 hold the frame.
 * Every other register is the asm's to clobber: the code generator saves
 * the callee-saved ones in the prologue of a function that clobbers them.
 */
static const struct ir_asm_spelling riscv64_spellings[] = {
	{ "zero", "zero", IR_ASM_RESERVED_OTHER },
	{ "x0", "zero", IR_ASM_RESERVED_OTHER },
	{ "ra", "ra", IR_ASM_FREE },
	{ "x1", "ra", IR_ASM_FREE },
	{ "sp", "sp", IR_ASM_RESERVED_STACK },
	{ "x2", "sp", IR_ASM_RESERVED_STACK },
	{ "gp", "gp", IR_ASM_RESERVED_OTHER },
	{ "x3", "gp", IR_ASM_RESERVED_OTHER },
	{ "tp", "tp", IR_ASM_RESERVED_OTHER },
	{ "x4", "tp", IR_ASM_RESERVED_OTHER },
	{ "t0", "t0", IR_ASM_FREE },
	{ "x5", "t0", IR_ASM_FREE },
	{ "t1", "t1", IR_ASM_FREE },
	{ "x6", "t1", IR_ASM_FREE },
	{ "t2", "t2", IR_ASM_FREE },
	{ "x7", "t2", IR_ASM_FREE },
	{ "s0", "s0", IR_ASM_RESERVED_STACK },
	{ "x8", "s0", IR_ASM_RESERVED_STACK },
	{ "fp", "s0", IR_ASM_RESERVED_STACK },
	{ "s1", "s1", IR_ASM_FREE },
	{ "x9", "s1", IR_ASM_FREE },
	{ "a0", "a0", IR_ASM_FREE },
	{ "x10", "a0", IR_ASM_FREE },
	{ "a1", "a1", IR_ASM_FREE },
	{ "x11", "a1", IR_ASM_FREE },
	{ "a2", "a2", IR_ASM_FREE },
	{ "x12", "a2", IR_ASM_FREE },
	{ "a3", "a3", IR_ASM_FREE },
	{ "x13", "a3", IR_ASM_FREE },
	{ "a4", "a4", IR_ASM_FREE },
	{ "x14", "a4", IR_ASM_FREE },
	{ "a5", "a5", IR_ASM_FREE },
	{ "x15", "a5", IR_ASM_FREE },
	{ "a6", "a6", IR_ASM_FREE },
	{ "x16", "a6", IR_ASM_FREE },
	{ "a7", "a7", IR_ASM_FREE },
	{ "x17", "a7", IR_ASM_FREE },
	{ "s2", "s2", IR_ASM_FREE },
	{ "x18", "s2", IR_ASM_FREE },
	{ "s3", "s3", IR_ASM_FREE },
	{ "x19", "s3", IR_ASM_FREE },
	{ "s4", "s4", IR_ASM_FREE },
	{ "x20", "s4", IR_ASM_FREE },
	{ "s5", "s5", IR_ASM_FREE },
	{ "x21", "s5", IR_ASM_FREE },
	{ "s6", "s6", IR_ASM_FREE },
	{ "x22", "s6", IR_ASM_FREE },
	{ "s7", "s7", IR_ASM_FREE },
	{ "x23", "s7", IR_ASM_FREE },
	{ "s8", "s8", IR_ASM_FREE },
	{ "x24", "s8", IR_ASM_FREE },
	{ "s9", "s9", IR_ASM_FREE },
	{ "x25", "s9", IR_ASM_FREE },
	{ "s10", "s10", IR_ASM_FREE },
	{ "x26", "s10", IR_ASM_FREE },
	{ "s11", "s11", IR_ASM_FREE },
	{ "x27", "s11", IR_ASM_FREE },
	{ "t3", "t3", IR_ASM_FREE },
	{ "x28", "t3", IR_ASM_FREE },
	{ "t4", "t4", IR_ASM_FREE },
	{ "x29", "t4", IR_ASM_FREE },
	{ "t5", "t5", IR_ASM_FREE },
	{ "x30", "t5", IR_ASM_FREE },
	{ "t6", "t6", IR_ASM_FREE },
	{ "x31", "t6", IR_ASM_FREE },
	{ "ft0", "ft0", IR_ASM_FREE },
	{ "f0", "ft0", IR_ASM_FREE },
	{ "ft1", "ft1", IR_ASM_FREE },
	{ "f1", "ft1", IR_ASM_FREE },
	{ "ft2", "ft2", IR_ASM_FREE },
	{ "f2", "ft2", IR_ASM_FREE },
	{ "ft3", "ft3", IR_ASM_FREE },
	{ "f3", "ft3", IR_ASM_FREE },
	{ "ft4", "ft4", IR_ASM_FREE },
	{ "f4", "ft4", IR_ASM_FREE },
	{ "ft5", "ft5", IR_ASM_FREE },
	{ "f5", "ft5", IR_ASM_FREE },
	{ "ft6", "ft6", IR_ASM_FREE },
	{ "f6", "ft6", IR_ASM_FREE },
	{ "ft7", "ft7", IR_ASM_FREE },
	{ "f7", "ft7", IR_ASM_FREE },
	{ "fs0", "fs0", IR_ASM_FREE },
	{ "f8", "fs0", IR_ASM_FREE },
	{ "fs1", "fs1", IR_ASM_FREE },
	{ "f9", "fs1", IR_ASM_FREE },
	{ "fa0", "fa0", IR_ASM_FREE },
	{ "f10", "fa0", IR_ASM_FREE },
	{ "fa1", "fa1", IR_ASM_FREE },
	{ "f11", "fa1", IR_ASM_FREE },
	{ "fa2", "fa2", IR_ASM_FREE },
	{ "f12", "fa2", IR_ASM_FREE },
	{ "fa3", "fa3", IR_ASM_FREE },
	{ "f13", "fa3", IR_ASM_FREE },
	{ "fa4", "fa4", IR_ASM_FREE },
	{ "f14", "fa4", IR_ASM_FREE },
	{ "fa5", "fa5", IR_ASM_FREE },
	{ "f15", "fa5", IR_ASM_FREE },
	{ "fa6", "fa6", IR_ASM_FREE },
	{ "f16", "fa6", IR_ASM_FREE },
	{ "fa7", "fa7", IR_ASM_FREE },
	{ "f17", "fa7", IR_ASM_FREE },
	{ "fs2", "fs2", IR_ASM_FREE },
	{ "f18", "fs2", IR_ASM_FREE },
	{ "fs3", "fs3", IR_ASM_FREE },
	{ "f19", "fs3", IR_ASM_FREE },
	{ "fs4", "fs4", IR_ASM_FREE },
	{ "f20", "fs4", IR_ASM_FREE },
	{ "fs5", "fs5", IR_ASM_FREE },
	{ "f21", "fs5", IR_ASM_FREE },
	{ "fs6", "fs6", IR_ASM_FREE },
	{ "f22", "fs6", IR_ASM_FREE },
	{ "fs7", "fs7", IR_ASM_FREE },
	{ "f23", "fs7", IR_ASM_FREE },
	{ "fs8", "fs8", IR_ASM_FREE },
	{ "f24", "fs8", IR_ASM_FREE },
	{ "fs9", "fs9", IR_ASM_FREE },
	{ "f25", "fs9", IR_ASM_FREE },
	{ "fs10", "fs10", IR_ASM_FREE },
	{ "f26", "fs10", IR_ASM_FREE },
	{ "fs11", "fs11", IR_ASM_FREE },
	{ "f27", "fs11", IR_ASM_FREE },
	{ "ft8", "ft8", IR_ASM_FREE },
	{ "f28", "ft8", IR_ASM_FREE },
	{ "ft9", "ft9", IR_ASM_FREE },
	{ "f29", "ft9", IR_ASM_FREE },
	{ "ft10", "ft10", IR_ASM_FREE },
	{ "f30", "ft10", IR_ASM_FREE },
	{ "ft11", "ft11", IR_ASM_FREE },
	{ "f31", "ft11", IR_ASM_FREE },
	{ NULL, NULL, 0 }
};

/*
 * The registers of AArch64: x0 to x30 (also written w0 to w30), the stack
 * pointer, the zero register, and the floating-point and vector registers
 * v0 to v31 (also written q, d, s, h and b).  x18 is the platform register
 * and xzr is not an allocatable register, so the compiler keeps them; sp and
 * the frame pointer x29 hold the frame.  x15, x16, x17, v30 and v31 are the
 * code generator's scratch registers, but they hold a value only inside one
 * instruction, so an asm statement, which is one instruction to it, may
 * clobber them.  The callee-saved registers (x19 to x28, v8 to v15) are the
 * asm's to clobber: the code generator saves them in the prologue of a
 * function that clobbers them, and x30 is saved by the frame record.
 */
static const struct ir_asm_spelling arm64_spellings[] = {
	/* The general-purpose registers, in the 64 bit and the 32 bit spelling. */
	{ "x0", "x0", IR_ASM_FREE },
	{ "w0", "x0", IR_ASM_FREE },
	{ "x1", "x1", IR_ASM_FREE },
	{ "w1", "x1", IR_ASM_FREE },
	{ "x2", "x2", IR_ASM_FREE },
	{ "w2", "x2", IR_ASM_FREE },
	{ "x3", "x3", IR_ASM_FREE },
	{ "w3", "x3", IR_ASM_FREE },
	{ "x4", "x4", IR_ASM_FREE },
	{ "w4", "x4", IR_ASM_FREE },
	{ "x5", "x5", IR_ASM_FREE },
	{ "w5", "x5", IR_ASM_FREE },
	{ "x6", "x6", IR_ASM_FREE },
	{ "w6", "x6", IR_ASM_FREE },
	{ "x7", "x7", IR_ASM_FREE },
	{ "w7", "x7", IR_ASM_FREE },
	{ "x8", "x8", IR_ASM_FREE },
	{ "w8", "x8", IR_ASM_FREE },
	{ "x9", "x9", IR_ASM_FREE },
	{ "w9", "x9", IR_ASM_FREE },
	{ "x10", "x10", IR_ASM_FREE },
	{ "w10", "x10", IR_ASM_FREE },
	{ "x11", "x11", IR_ASM_FREE },
	{ "w11", "x11", IR_ASM_FREE },
	{ "x12", "x12", IR_ASM_FREE },
	{ "w12", "x12", IR_ASM_FREE },
	{ "x13", "x13", IR_ASM_FREE },
	{ "w13", "x13", IR_ASM_FREE },
	{ "x14", "x14", IR_ASM_FREE },
	{ "w14", "x14", IR_ASM_FREE },
	{ "x15", "x15", IR_ASM_FREE },
	{ "w15", "x15", IR_ASM_FREE },
	{ "x16", "x16", IR_ASM_FREE },
	{ "w16", "x16", IR_ASM_FREE },
	{ "x17", "x17", IR_ASM_FREE },
	{ "w17", "x17", IR_ASM_FREE },
	{ "x18", "x18", IR_ASM_RESERVED_OTHER },
	{ "w18", "x18", IR_ASM_RESERVED_OTHER },
	{ "x19", "x19", IR_ASM_FREE },
	{ "w19", "x19", IR_ASM_FREE },
	{ "x20", "x20", IR_ASM_FREE },
	{ "w20", "x20", IR_ASM_FREE },
	{ "x21", "x21", IR_ASM_FREE },
	{ "w21", "x21", IR_ASM_FREE },
	{ "x22", "x22", IR_ASM_FREE },
	{ "w22", "x22", IR_ASM_FREE },
	{ "x23", "x23", IR_ASM_FREE },
	{ "w23", "x23", IR_ASM_FREE },
	{ "x24", "x24", IR_ASM_FREE },
	{ "w24", "x24", IR_ASM_FREE },
	{ "x25", "x25", IR_ASM_FREE },
	{ "w25", "x25", IR_ASM_FREE },
	{ "x26", "x26", IR_ASM_FREE },
	{ "w26", "x26", IR_ASM_FREE },
	{ "x27", "x27", IR_ASM_FREE },
	{ "w27", "x27", IR_ASM_FREE },
	{ "x28", "x28", IR_ASM_FREE },
	{ "w28", "x28", IR_ASM_FREE },
	{ "x29", "x29", IR_ASM_RESERVED_STACK },
	{ "w29", "x29", IR_ASM_RESERVED_STACK },
	{ "fp", "x29", IR_ASM_RESERVED_STACK },
	{ "x30", "x30", IR_ASM_FREE },
	{ "w30", "x30", IR_ASM_FREE },
	{ "lr", "x30", IR_ASM_FREE },

	/* The stack pointer and the zero register: a clobber cannot name them. */
	{ "sp", "sp", IR_ASM_RESERVED_STACK },
	{ "wsp", "sp", IR_ASM_RESERVED_STACK },
	{ "xzr", "xzr", IR_ASM_RESERVED_OTHER },
	{ "wzr", "xzr", IR_ASM_RESERVED_OTHER },

	/* The floating-point and vector registers, in every width they are written in. */
	{ "v0", "v0", IR_ASM_FREE },
	{ "q0", "v0", IR_ASM_FREE },
	{ "d0", "v0", IR_ASM_FREE },
	{ "s0", "v0", IR_ASM_FREE },
	{ "h0", "v0", IR_ASM_FREE },
	{ "b0", "v0", IR_ASM_FREE },
	{ "v1", "v1", IR_ASM_FREE },
	{ "q1", "v1", IR_ASM_FREE },
	{ "d1", "v1", IR_ASM_FREE },
	{ "s1", "v1", IR_ASM_FREE },
	{ "h1", "v1", IR_ASM_FREE },
	{ "b1", "v1", IR_ASM_FREE },
	{ "v2", "v2", IR_ASM_FREE },
	{ "q2", "v2", IR_ASM_FREE },
	{ "d2", "v2", IR_ASM_FREE },
	{ "s2", "v2", IR_ASM_FREE },
	{ "h2", "v2", IR_ASM_FREE },
	{ "b2", "v2", IR_ASM_FREE },
	{ "v3", "v3", IR_ASM_FREE },
	{ "q3", "v3", IR_ASM_FREE },
	{ "d3", "v3", IR_ASM_FREE },
	{ "s3", "v3", IR_ASM_FREE },
	{ "h3", "v3", IR_ASM_FREE },
	{ "b3", "v3", IR_ASM_FREE },
	{ "v4", "v4", IR_ASM_FREE },
	{ "q4", "v4", IR_ASM_FREE },
	{ "d4", "v4", IR_ASM_FREE },
	{ "s4", "v4", IR_ASM_FREE },
	{ "h4", "v4", IR_ASM_FREE },
	{ "b4", "v4", IR_ASM_FREE },
	{ "v5", "v5", IR_ASM_FREE },
	{ "q5", "v5", IR_ASM_FREE },
	{ "d5", "v5", IR_ASM_FREE },
	{ "s5", "v5", IR_ASM_FREE },
	{ "h5", "v5", IR_ASM_FREE },
	{ "b5", "v5", IR_ASM_FREE },
	{ "v6", "v6", IR_ASM_FREE },
	{ "q6", "v6", IR_ASM_FREE },
	{ "d6", "v6", IR_ASM_FREE },
	{ "s6", "v6", IR_ASM_FREE },
	{ "h6", "v6", IR_ASM_FREE },
	{ "b6", "v6", IR_ASM_FREE },
	{ "v7", "v7", IR_ASM_FREE },
	{ "q7", "v7", IR_ASM_FREE },
	{ "d7", "v7", IR_ASM_FREE },
	{ "s7", "v7", IR_ASM_FREE },
	{ "h7", "v7", IR_ASM_FREE },
	{ "b7", "v7", IR_ASM_FREE },
	{ "v8", "v8", IR_ASM_FREE },
	{ "q8", "v8", IR_ASM_FREE },
	{ "d8", "v8", IR_ASM_FREE },
	{ "s8", "v8", IR_ASM_FREE },
	{ "h8", "v8", IR_ASM_FREE },
	{ "b8", "v8", IR_ASM_FREE },
	{ "v9", "v9", IR_ASM_FREE },
	{ "q9", "v9", IR_ASM_FREE },
	{ "d9", "v9", IR_ASM_FREE },
	{ "s9", "v9", IR_ASM_FREE },
	{ "h9", "v9", IR_ASM_FREE },
	{ "b9", "v9", IR_ASM_FREE },
	{ "v10", "v10", IR_ASM_FREE },
	{ "q10", "v10", IR_ASM_FREE },
	{ "d10", "v10", IR_ASM_FREE },
	{ "s10", "v10", IR_ASM_FREE },
	{ "h10", "v10", IR_ASM_FREE },
	{ "b10", "v10", IR_ASM_FREE },
	{ "v11", "v11", IR_ASM_FREE },
	{ "q11", "v11", IR_ASM_FREE },
	{ "d11", "v11", IR_ASM_FREE },
	{ "s11", "v11", IR_ASM_FREE },
	{ "h11", "v11", IR_ASM_FREE },
	{ "b11", "v11", IR_ASM_FREE },
	{ "v12", "v12", IR_ASM_FREE },
	{ "q12", "v12", IR_ASM_FREE },
	{ "d12", "v12", IR_ASM_FREE },
	{ "s12", "v12", IR_ASM_FREE },
	{ "h12", "v12", IR_ASM_FREE },
	{ "b12", "v12", IR_ASM_FREE },
	{ "v13", "v13", IR_ASM_FREE },
	{ "q13", "v13", IR_ASM_FREE },
	{ "d13", "v13", IR_ASM_FREE },
	{ "s13", "v13", IR_ASM_FREE },
	{ "h13", "v13", IR_ASM_FREE },
	{ "b13", "v13", IR_ASM_FREE },
	{ "v14", "v14", IR_ASM_FREE },
	{ "q14", "v14", IR_ASM_FREE },
	{ "d14", "v14", IR_ASM_FREE },
	{ "s14", "v14", IR_ASM_FREE },
	{ "h14", "v14", IR_ASM_FREE },
	{ "b14", "v14", IR_ASM_FREE },
	{ "v15", "v15", IR_ASM_FREE },
	{ "q15", "v15", IR_ASM_FREE },
	{ "d15", "v15", IR_ASM_FREE },
	{ "s15", "v15", IR_ASM_FREE },
	{ "h15", "v15", IR_ASM_FREE },
	{ "b15", "v15", IR_ASM_FREE },
	{ "v16", "v16", IR_ASM_FREE },
	{ "q16", "v16", IR_ASM_FREE },
	{ "d16", "v16", IR_ASM_FREE },
	{ "s16", "v16", IR_ASM_FREE },
	{ "h16", "v16", IR_ASM_FREE },
	{ "b16", "v16", IR_ASM_FREE },
	{ "v17", "v17", IR_ASM_FREE },
	{ "q17", "v17", IR_ASM_FREE },
	{ "d17", "v17", IR_ASM_FREE },
	{ "s17", "v17", IR_ASM_FREE },
	{ "h17", "v17", IR_ASM_FREE },
	{ "b17", "v17", IR_ASM_FREE },
	{ "v18", "v18", IR_ASM_FREE },
	{ "q18", "v18", IR_ASM_FREE },
	{ "d18", "v18", IR_ASM_FREE },
	{ "s18", "v18", IR_ASM_FREE },
	{ "h18", "v18", IR_ASM_FREE },
	{ "b18", "v18", IR_ASM_FREE },
	{ "v19", "v19", IR_ASM_FREE },
	{ "q19", "v19", IR_ASM_FREE },
	{ "d19", "v19", IR_ASM_FREE },
	{ "s19", "v19", IR_ASM_FREE },
	{ "h19", "v19", IR_ASM_FREE },
	{ "b19", "v19", IR_ASM_FREE },
	{ "v20", "v20", IR_ASM_FREE },
	{ "q20", "v20", IR_ASM_FREE },
	{ "d20", "v20", IR_ASM_FREE },
	{ "s20", "v20", IR_ASM_FREE },
	{ "h20", "v20", IR_ASM_FREE },
	{ "b20", "v20", IR_ASM_FREE },
	{ "v21", "v21", IR_ASM_FREE },
	{ "q21", "v21", IR_ASM_FREE },
	{ "d21", "v21", IR_ASM_FREE },
	{ "s21", "v21", IR_ASM_FREE },
	{ "h21", "v21", IR_ASM_FREE },
	{ "b21", "v21", IR_ASM_FREE },
	{ "v22", "v22", IR_ASM_FREE },
	{ "q22", "v22", IR_ASM_FREE },
	{ "d22", "v22", IR_ASM_FREE },
	{ "s22", "v22", IR_ASM_FREE },
	{ "h22", "v22", IR_ASM_FREE },
	{ "b22", "v22", IR_ASM_FREE },
	{ "v23", "v23", IR_ASM_FREE },
	{ "q23", "v23", IR_ASM_FREE },
	{ "d23", "v23", IR_ASM_FREE },
	{ "s23", "v23", IR_ASM_FREE },
	{ "h23", "v23", IR_ASM_FREE },
	{ "b23", "v23", IR_ASM_FREE },
	{ "v24", "v24", IR_ASM_FREE },
	{ "q24", "v24", IR_ASM_FREE },
	{ "d24", "v24", IR_ASM_FREE },
	{ "s24", "v24", IR_ASM_FREE },
	{ "h24", "v24", IR_ASM_FREE },
	{ "b24", "v24", IR_ASM_FREE },
	{ "v25", "v25", IR_ASM_FREE },
	{ "q25", "v25", IR_ASM_FREE },
	{ "d25", "v25", IR_ASM_FREE },
	{ "s25", "v25", IR_ASM_FREE },
	{ "h25", "v25", IR_ASM_FREE },
	{ "b25", "v25", IR_ASM_FREE },
	{ "v26", "v26", IR_ASM_FREE },
	{ "q26", "v26", IR_ASM_FREE },
	{ "d26", "v26", IR_ASM_FREE },
	{ "s26", "v26", IR_ASM_FREE },
	{ "h26", "v26", IR_ASM_FREE },
	{ "b26", "v26", IR_ASM_FREE },
	{ "v27", "v27", IR_ASM_FREE },
	{ "q27", "v27", IR_ASM_FREE },
	{ "d27", "v27", IR_ASM_FREE },
	{ "s27", "v27", IR_ASM_FREE },
	{ "h27", "v27", IR_ASM_FREE },
	{ "b27", "v27", IR_ASM_FREE },
	{ "v28", "v28", IR_ASM_FREE },
	{ "q28", "v28", IR_ASM_FREE },
	{ "d28", "v28", IR_ASM_FREE },
	{ "s28", "v28", IR_ASM_FREE },
	{ "h28", "v28", IR_ASM_FREE },
	{ "b28", "v28", IR_ASM_FREE },
	{ "v29", "v29", IR_ASM_FREE },
	{ "q29", "v29", IR_ASM_FREE },
	{ "d29", "v29", IR_ASM_FREE },
	{ "s29", "v29", IR_ASM_FREE },
	{ "h29", "v29", IR_ASM_FREE },
	{ "b29", "v29", IR_ASM_FREE },
	{ "v30", "v30", IR_ASM_FREE },
	{ "q30", "v30", IR_ASM_FREE },
	{ "d30", "v30", IR_ASM_FREE },
	{ "s30", "v30", IR_ASM_FREE },
	{ "h30", "v30", IR_ASM_FREE },
	{ "b30", "v30", IR_ASM_FREE },
	{ "v31", "v31", IR_ASM_FREE },
	{ "q31", "v31", IR_ASM_FREE },
	{ "d31", "v31", IR_ASM_FREE },
	{ "s31", "v31", IR_ASM_FREE },
	{ "h31", "v31", IR_ASM_FREE },
	{ "b31", "v31", IR_ASM_FREE },
	{ NULL, NULL, 0 }
};

static const struct ir_asm_target x86_64_target = {
	ZC_ARCH_X86_64,
	"rabcdSDQ",
	"x",
	"abcdSD",
	x86_64_fixed_names,
	x86_64_spellings,
	"kqwbh",
	"",
	"c",
	"q",
	"IJKLMNOeZ"
};

static const struct ir_asm_target i386_target = {
	ZC_ARCH_I386,
	"rabcdSDQ",
	"",
	"abcdSD",
	i386_fixed_names,
	i386_spellings,
	"kwbh",
	"",
	"c",
	"q",
	"IJKLMNOeZ"
};

static const struct ir_asm_target riscv64_target = {
	ZC_ARCH_RISCV64,
	"r",
	"f",
	"",
	NULL,
	riscv64_spellings,
	"",
	"",
	"c",
	"",
	"IJK"
};

static const struct ir_asm_target arm64_target = {
	ZC_ARCH_ARM64,
	"r",
	"w",
	"",
	NULL,
	arm64_spellings,
	"wx",
	"bhsdq",
	"c",
	"",
	"IJKLMNZ"
};

/*
 * Returns the table of a target that has asm statements, or NULL.
 */
const struct ir_asm_target *
ir_asm_target_of(
	enum zc_arch arch)
{
	/* x86_64, i386, arm64 and riscv64 have one so far. */
	if (arch == ZC_ARCH_X86_64)
		return &x86_64_target;

	if (arch == ZC_ARCH_I386)
		return &i386_target;

	if (arch == ZC_ARCH_ARM64)
		return &arm64_target;

	if (arch == ZC_ARCH_RISCV64)
		return &riscv64_target;

	/* Succeeded: no other target has asm statements. */
	return NULL;
}

/*
 * Returns the register a constraint letter fixes (a b c d S D on x86_64),
 * or NULL for a letter that fixes none.
 */
const char *
ir_asm_fixed_name(
	const struct ir_asm_target *target,
	int letter)
{
	unsigned index;

	if (letter == '\0')
		return NULL;

	/* The letters are in the order of the registers they fix. */
	for (index = 0;
	     target->fixed_letters[index] != '\0';
	     index++) {
		if (target->fixed_letters[index] == letter)
			return target->fixed_names[index];
	}

	/* The other letters leave the register to the code generator. */
	return NULL;
}

/*
 * Returns the canonical name of a register a clobber spells, or NULL when
 * the spelling names none.  reserved tells whether the asm may clobber it.
 */
const char *
ir_asm_register_name(
	const struct ir_asm_target *target,
	const char *spelling,
	unsigned char *reserved)
{
	const struct ir_asm_spelling *entry;

	*reserved = IR_ASM_FREE;
	for (entry = target->spellings;
	     entry->spelling != NULL;
	     entry++) {
		if (strcmp(entry->spelling, spelling) == 0) {
			*reserved = entry->reserved;
			return entry->name;
		}
	}

	/* Succeeded: the spelling names no register. */
	return NULL;
}

/*
 * Tells whether a name is the canonical name of a register an asm may
 * clobber, as the IR keeps it.
 */
int
ir_asm_is_clobber_name(
	const struct ir_asm_target *target,
	const char *name)
{
	const struct ir_asm_spelling *entry;

	for (entry = target->spellings;
	     entry->spelling != NULL;
	     entry++) {
		if (entry->reserved == IR_ASM_FREE && strcmp(entry->name, name) == 0)
			return 1;
	}

	/* Succeeded: no such register. */
	return 0;
}

/*
 * Tells whether a canonical register name is a floating or vector register:
 * xmm on x86_64, v on arm64 and f on riscv64.
 */
int
ir_asm_register_is_vector(
	const struct ir_asm_target *target,
	const char *name)
{
	if (target->arch == ZC_ARCH_X86_64)
		return strncmp(name, "xmm", 3) == 0;

	if (target->arch == ZC_ARCH_ARM64)
		return name[0] == 'v';

	if (target->arch == ZC_ARCH_RISCV64)
		return name[0] == 'f';

	/* Succeeded: no other target has asm statements. */
	return 0;
}
