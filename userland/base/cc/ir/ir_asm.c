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
 * (r, m, i, n and the digits), Machine Constraints (the x86 letters a, b,
 * c, d, S, D and x; the RISC-V letter f) and Generic Operand Modifiers (the
 * modifier c); the x86-64 System V psABI and the RISC-V psABI (the names of
 * the registers).
 */

#include <string.h>

#include "ir/ir.h"

/* The legacy registers, r8 to r15 and the vector registers of x86_64, with the spellings a clobber may use. */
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

static const struct ir_asm_target x86_64_target = {
	ZC_ARCH_X86_64,
	"rabcdSD",
	"x",
	"abcdSD",
	x86_64_fixed_names,
	x86_64_spellings,
	"kqwb",
	"",
	"c"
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
	"c"
};

/*
 * Returns the table of a target that has asm statements, or NULL.
 */
const struct ir_asm_target *
ir_asm_target_of(
	enum zc_arch arch)
{
	/* x86_64 and riscv64 have one so far. */
	if (arch == ZC_ARCH_X86_64)
		return &x86_64_target;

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
