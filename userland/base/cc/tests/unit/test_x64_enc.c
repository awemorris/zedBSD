/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the x86_64 encoder against bytes worked out by hand from the instruction set reference.
 *
 * The expected bytes follow the Intel SDM Vol. 2: the opcode tables of each
 * instruction's page, Chapter 2 (the REX prefix, Table 2-4; the ModRM and SIB
 * bytes, Tables 2-2 and 2-3) and the relocation table of the System V
 * x86_64 ABI.  Each row of a table of vectors says how its bytes follow.  The
 * host assembler was used afterwards only to compare: where it chooses another
 * valid encoding for a jump (rel8), the table keeps the form this encoder is
 * designed to write.
 *
 * Most tests assemble a line of text and compare the bytes and relocations of
 * the resulting object, which tests the operand parser, the encoder and the
 * fixup hooks together.  The fixup tests also call the encoder with parsed
 * operands built by hand.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "x86_64/x64.h"

/* The longest instruction text or byte string any test builds. */
#define TEXT_SIZE	256

/* The most bytes any test assembles. */
#define BYTES_SIZE	64

/*
 * One text of assembly and the bytes it assembles to, with how the manual gives them.
 */
struct x64_vector {
	const char *text;		/* AT&T text of one statement or more, separated by newlines */
	const char *bytes;		/* the expected contents of .text, as hex bytes */
	const char *derivation;		/* how the bytes follow from the manual */
};

/*
 * One relocation an assembly is expected to leave in .text.
 */
struct x64_expected_reloc {
	uint32_t type;			/* the R_X86_64_* number */
	uint64_t offset;		/* within .text */
	int64_t addend;
	const char *symbol;		/* the name of the symbol, or NULL when it is not checked */
};

/*
 * One text of assembly with its bytes and the relocations it leaves.
 */
struct x64_reloc_vector {
	const char *text;
	const char *bytes;
	unsigned reloc_count;
	struct x64_expected_reloc relocs[2];
	const char *derivation;
};

/*
 * One case of the fixup writer: a relocation type, the size of its field, a value and what is expected.
 */
struct fixup_case {
	uint32_t type;
	unsigned size;
	int64_t value;
	int status;			/* 0 written, 1 left as a relocation, -1 refused */
	const char *bytes;		/* the field after a write; ignored otherwise */
};

/*
 * Where the assembler's messages go in the tests: a scratch file nobody reads.
 */
static FILE *diagnostic_stream;

/* The names of the general registers by size, in hardware number order. */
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

/*
 * The instructions of the C runtime start files and the system call stubs, and the other forms they use.
 */
static const struct x64_vector crt_vectors[] = {
	{ "xorq %rbp, %rbp", "48 31 ED", "XOR r/m64,r64 = REX.W 31 /r; reg=rbp(5) rm=rbp(5) mod 11 -> ModRM 11 101 101" },
	{ "movq %rsp, %r12", "49 89 E4", "MOV r/m64,r64 = REX.W 89 /r; reg=rsp(4), rm=r12 (B=1, 100) -> REX 0100 1001, ModRM 11 100 100" },
	{ "movq (%r12), %rdi", "49 8B 3C 24", "8B /r; reg=rdi(7); base r12 has low bits 100 so SIB; disp 0 -> mod 00: ModRM 00 111 100, SIB 00 100 100, REX.W+B" },
	{ "leaq 8(%r12), %rsi", "49 8D 74 24 08", "LEA = REX.W 8D /r; reg=rsi(6); mod 01 rm 100 -> 74; SIB 24; disp8 08" },
	{ "leaq 16(%r12,%rdi,8), %rdx", "49 8D 54 FC 10", "reg=rdx(2); mod 01 rm 100 -> 54; SIB scale 8=11 index rdi=111 base r12=100 -> FC; disp8 10" },
	{ "movq %rax, %rdi", "48 89 C7", "89 /r; reg=rax(0) rm=rdi(7): ModRM 11 000 111" },
	{ "movq %rdi, %rax", "48 89 F8", "reg=rdi(7) rm=rax(0): ModRM 11 111 000" },
	{ "pushq %rbx", "53", "PUSH r64 = 50+rd; rbx=3" },
	{ "pushq %rbp", "55", "50+5" },
	{ "popq %rbp", "5D", "POP r64 = 58+rd; 58+5" },
	{ "popq %rbx", "5B", "58+3" },
	{ "movq %rsi, %rbx", "48 89 F3", "reg=rsi(6) rm=rbx(3): ModRM 11 110 011" },
	{ "movq %rdx, %r10", "49 89 D2", "reg=rdx(2) rm=r10 (B, 010): ModRM 11 010 010, REX.W+B" },
	{ "movq %rcx, %rdx", "48 89 CA", "reg=rcx(1) rm=rdx(2): ModRM 11 001 010" },
	{ "movq %r8, %rsi", "4C 89 C6", "reg=r8 (R, 000) rm=rsi(6): ModRM 11 000 110, REX.W+R = 0100 1100" },
	{ "movq %r9, %rdi", "4C 89 CF", "reg=r9 (R, 001) rm=rdi(7): ModRM 11 001 111" },
	{ "movq 24(%rsp), %rbp", "48 8B 6C 24 18", "8B /r; reg=rbp(5); mod 01 rm 100 -> 6C; SIB 24; disp8 18" },
	{ "syscall", "0F 05", "SYSCALL = 0F 05" },
	{ "ret", "C3", "RET = C3" },
	{ "ud2", "0F 0B", "UD2 = 0F 0B" },
	{ "pause", "F3 90", "PAUSE = F3 90" },
	{ "nop", "90", "NOP = 90" },
	{ "int $0xc2", "CD C2", "INT imm8 = CD ib" },
	{ "cmpq $-4095, %rax", "48 3D 01 F0 FF FF", "CMP RAX,imm32 = REX.W 3D id (-4095 is not an imm8): imm32 0xFFFFF001 little endian" },
	{ "movq $169, %rax", "48 C7 C0 A9 00 00 00", "MOV r/m64,imm32 = REX.W C7 /0 id: ModRM 11 000 000" },
	{ "movq $1, %rax", "48 C7 C0 01 00 00 00", "same" },
	{ "movq $127, %rbx", "48 C7 C3 7F 00 00 00", "ModRM 11 000 011" },
	{ "movq $80, %rax", "48 C7 C0 50 00 00 00", "same" },
	{ "testq %rax, %rax", "48 85 C0", "TEST r/m64,r64 = REX.W 85 /r; ModRM 11 000 000" },
	{ "andq $-16, %rsp", "48 83 E4 F0", "AND r/m64,imm8 = REX.W 83 /4 ib; ModRM 11 100 100; imm8 F0" },
	{ "call *%r12", "41 FF D4", "CALL r/m64 = FF /2; ModRM 11 010 100; REX.B = 41" },
	{ "call *%rax", "FF D0", "FF /2; ModRM 11 010 000" },
	{ "jmp *%rax", "FF E0", "JMP r/m64 = FF /4; ModRM 11 100 000" },
	{ "pushq %r12", "41 54", "50+rd with r12 = 8+4: REX.B, 54" },
	{ "pushq %r13", "41 55", "50+5 with REX.B" },
	{ "pushq %r14", "41 56", "50+6 with REX.B" },
	{ "popq %r14", "41 5E", "58+6 with REX.B" },
	{ "popq %r13", "41 5D", "58+5 with REX.B" },
	{ "popq %r12", "41 5C", "58+4 with REX.B" },
	{ "popq %rdx", "5A", "58+2" },
	{ "pushq %rdx", "52", "50+2" },
	{ "movq %rdi, %r12", "49 89 FC", "reg=rdi(7) rm=r12 (B, 100): ModRM 11 111 100" },
	{ "movq %rsi, %r13", "49 89 F5", "reg=rsi(6) rm=r13 (B, 101): ModRM 11 110 101" },
	{ "movq %rdx, %r14", "49 89 D6", "reg=rdx(2) rm=r14 (B, 110): ModRM 11 010 110" },
	{ "movq %r14, %rsp", "4C 89 F4", "reg=r14 (R, 110) rm=rsp(4): ModRM 11 110 100" },
	{ "movq %r13, %rdi", "4C 89 EF", "reg=r13 (R, 101) rm=rdi(7): ModRM 11 101 111" },
	{ "movq %r12, %rdi", "4C 89 E7", "reg=r12 (R, 100) rm=rdi(7): ModRM 11 100 111" },
	{ "movq %r12, %rsp", "4C 89 E4", "reg=r12 (R, 100) rm=rsp(4): ModRM 11 100 100, REX.W+R = 0100 1100" },
	{ "movq 0(%rsp), %rbx", "48 8B 1C 24", "8B /r; reg=rbx(3); rsp base needs SIB, disp 0 -> mod 00: ModRM 00 011 100 = 1C, SIB 24" },
	{ "movq $0, %rax", "48 C7 C0 00 00 00 00", "C7 /0 id" },
	{ "movq (%r12), %rsi", "49 8B 34 24", "reg=rsi(6): ModRM 00 110 100 = 34, SIB 24" },
	{ "movq %rbx, %rsi", "48 89 DE", "reg=rbx(3) rm=rsi(6): ModRM 11 011 110" },
	{ "movq 16(%rsp), %rax", "48 8B 44 24 10", "mod 01 reg 000 rm 100 = 44, SIB 24, disp8 10" },
};

/*
 * Each bit of the REX prefix, the byte registers that need an empty REX, and the order of REX after the other prefixes.
 */
static const struct x64_vector rex_vectors[] = {
	{ "movq %rax, %rbx", "48 89 C3", "W only: REX.W 89 /r, reg=rax rm=rbx" },
	{ "movq %r8, %rax", "4C 89 C0", "R: reg=r8 (bit 3 of the number is REX.R), ModRM 11 000 000" },
	{ "movq %rax, %r8", "49 89 C0", "B: rm=r8 (bit 3 is REX.B)" },
	{ "movq %r15, %r15", "4D 89 FF", "R and B both: REX.W+R+B = 0100 1101, ModRM 11 111 111" },
	{ "movq (%rax,%r9), %rbx", "4A 8B 1C 08", "X: index r9 bit 3 -> REX.W+X = 0100 1010; ModRM 00 011 100; SIB 00 001 000" },
	{ "movq (%r9,%rax), %rbx", "49 8B 1C 01", "B from base r9: SIB 00 000 001" },
	{ "movq (%r9,%r10,4), %r11", "4F 8B 1C 91", "W+R+X+B = 0100 1111; ModRM 00 011 100; SIB 10 010 001" },
	{ "movl %eax, %ebx", "89 C3", "no W: no REX; reg=eax(0) rm=ebx(3): ModRM 11 000 011" },
	{ "movl %r8d, %ebx", "44 89 C3", "R only: REX 0100 0100" },
	{ "movl %eax, %r8d", "41 89 C0", "B only: REX 0100 0001" },
	{ "movl (%rax,%r9), %ebx", "42 8B 1C 08", "X only: REX 0100 0010" },
	{ "movb %sil, %al", "40 88 F0", "spl/bpl/sil/dil need a REX prefix even with no bit set: reg=sil(6) rm=al(0): ModRM 11 110 000" },
	{ "movb %al, %dil", "40 88 C7", "reg=al(0) rm=dil(7)" },
	{ "movb %bpl, (%rax)", "40 88 28", "reg=bpl(5): ModRM 00 101 000" },
	{ "movb %spl, %al", "40 88 E0", "reg=spl(4): ModRM 11 100 000" },
	{ "movb %dil, %r8b", "41 88 F8", "reg=dil(7) rm=r8b: REX.B (already a REX) 0100 0001" },
	{ "movb %al, %cl", "88 C1", "no REX for al..bl: reg=al(0) rm=cl(1): ModRM 11 000 001" },
	{ "movzbl %sil, %eax", "40 0F B6 C6", "MOVZX r32,r/m8 = 0F B6 /r; reg=eax rm=sil(6): ModRM 11 000 110, REX 40" },
	{ "setl %sil", "40 0F 9C C6", "SETcc r/m8 = 0F 90+cc /0; cc l = 1100; ModRM 11 000 110, REX 40" },
	{ "movb $1, %sil", "40 B6 01", "MOV r8,imm8 = B0+rb; sil=6 -> B6, REX 40" },
	{ "movw %r9w, %ax", "66 44 89 C8", "operand-size prefix 66 comes before REX: REX.R, reg=r9(1) rm=ax(0): ModRM 11 001 000" },
	{ "cvtsi2ssq %r8, %xmm9", "F3 4D 0F 2A C8", "F3 prefix before REX; REX.W+R+B (xmm9 in reg, r8 in rm); 0F 2A /r; ModRM 11 001 000" },
	{ "movq %xmm1, %rax", "66 48 0F 7E C8", "MOVQ r/m64,xmm = 66 REX.W 0F 7E /r; reg=xmm1 rm=rax: ModRM 11 001 000" },
	{ "movq %rax, %xmm1", "66 48 0F 6E C8", "MOVQ xmm,r/m64 = 66 REX.W 0F 6E /r; reg=xmm1 rm=rax" },
	{ "movq %xmm9, %r10", "66 4D 0F 7E CA", "REX.W+R+B; reg=xmm9(001) rm=r10(010): ModRM 11 001 010" },
	{ "movsd %xmm8, (%r8)", "F2 45 0F 11 00", "MOVSD m64,xmm = F2 0F 11 /r; REX.R+B; reg=xmm8(000) mod 00 rm=r8(000)" },
};

/*
 * The ModRM and SIB forms of a memory operand worked out one by one: the special bases, the displacement sizes and the index forms.
 */
static const struct x64_vector modrm_memory_vectors[] = {
	{ "movq (%rax), %rbx", "48 8B 18", "mod 00 reg=rbx(3) rm=rax(0)" },
	{ "movq (%rcx), %rbx", "48 8B 19", "rm=rcx(1)" },
	{ "movq (%rsp), %rbx", "48 8B 1C 24", "rsp as base needs a SIB byte: rm=100, SIB 00 100 100" },
	{ "movq (%rbp), %rbx", "48 8B 5D 00", "rbp as base with mod 00 would mean disp32/RIP: mod 01 and disp8 0" },
	{ "movq (%r12), %rbx", "49 8B 1C 24", "r12 low bits 100: SIB; REX.B" },
	{ "movq (%r13), %rbx", "49 8B 5D 00", "r13 low bits 101: mod 01 disp8 0; REX.B" },
	{ "movq 8(%rbx), %rax", "48 8B 43 08", "mod 01 reg=0 rm=3 -> 43; disp8 08" },
	{ "movq 127(%rbx), %rax", "48 8B 43 7F", "largest disp8" },
	{ "movq 128(%rbx), %rax", "48 8B 83 80 00 00 00", "128 does not fit disp8 (signed): mod 10, disp32" },
	{ "movq -128(%rbx), %rax", "48 8B 43 80", "smallest disp8" },
	{ "movq -129(%rbx), %rax", "48 8B 83 7F FF FF FF", "disp32" },
	{ "movq 0x7fffffff(%rbx), %rax", "48 8B 83 FF FF FF 7F", "disp32 maximum" },
	{ "movq -0x80000000(%rbx), %rax", "48 8B 83 00 00 00 80", "disp32 minimum" },
	{ "movq 127(%rsp), %rax", "48 8B 44 24 7F", "mod 01 rm 100, SIB 24, disp8" },
	{ "movq 128(%r12), %rax", "49 8B 84 24 80 00 00 00", "mod 10 rm 100, SIB 24, disp32" },
	{ "movq -128(%r13), %rax", "49 8B 45 80", "mod 01 rm 101, disp8" },
	{ "movq (%rax,%rbx), %rcx", "48 8B 0C 18", "reg=rcx(1): ModRM 00 001 100; SIB scale 1 index rbx(3) base rax(0) = 00 011 000" },
	{ "movq (%rax,%rbx,2), %rcx", "48 8B 0C 58", "SIB 01 011 000" },
	{ "movq (%rax,%rbx,4), %rcx", "48 8B 0C 98", "SIB 10 011 000" },
	{ "movq (%rax,%rbx,8), %rcx", "48 8B 0C D8", "SIB 11 011 000" },
	{ "movq (%rbp,%rbx), %rcx", "48 8B 4C 1D 00", "base rbp: mod 01 disp8 0 -> ModRM 01 001 100, SIB 00 011 101" },
	{ "movq (%r13,%r12,8), %rcx", "4B 8B 4C E5 00", "index r12 (X, 100) is allowed; base r13 (B, 101): mod 01 disp8 0; REX.W+X+B" },
	{ "movq (%rsp,%rbx), %rcx", "48 8B 0C 1C", "base rsp with an index: SIB 00 011 100" },
	{ "movq 4(%rbp,%rcx,4), %rax", "48 8B 44 8D 04", "mod 01 rm 100; SIB 10 001 101; disp8 04" },
	{ "movq (,%r10,8), %rax", "4A 8B 04 D5 00 00 00 00", "no base: mod 00 rm 100, SIB 11 010 101 (base 101 = none), disp32 0; REX.W+X" },
	{ "movq 16(,%rbx,2), %rax", "48 8B 04 5D 10 00 00 00", "SIB 01 011 101, disp32 16" },
	{ "movq 8(%rip), %rax", "48 8B 05 08 00 00 00", "mod 00 rm 101: disp32 from the next instruction, a constant here" },
	{ "movq 0x100, %rax", "48 8B 04 25 00 01 00 00", "absolute: mod 00 rm 100, SIB 00 100 101, disp32" },
	{ "movq (%r15,%rdi,8), %rax", "49 8B 04 FF", "base r15 (B, low bits 111): no disp; SIB 11 111 111; REX.W+B" },
	{ "movq -1(%rsp,%r8,2), %rax", "4A 8B 44 44 FF", "REX.W+X; mod 01 rm 100; SIB 01 000 100; disp8 FF" },
	{ "movq (%rbp,%r12,1), %rax", "4A 8B 44 25 00", "REX.W+X; base rbp mod 01 disp8 0; SIB 00 100 101" },
	{ "movq 8(%rbp,%r12,2), %rax", "4A 8B 44 65 08", "REX.W+X; scale 2; SIB 01 100 101; disp8 08" },
	{ "movq 256(%r13,%r12,4), %rax", "4B 8B 84 A5 00 01 00 00", "REX.W+X+B; mod 10; SIB 10 100 101; disp32 256" },
	{ "movq -8(%r13,%r12,8), %rax", "4B 8B 44 E5 F8", "REX.W+X+B; mod 01; SIB 11 100 101; disp8 -8" },
	{ "movl 256(%rbp,%r12,4), %eax", "42 8B 84 A5 00 01 00 00", "REX.X; 32-bit; mod 10; SIB 10 100 101; disp32 256" },
};

/*
 * The edges of each immediate width and the choice between the short and the long immediate form.
 */
static const struct x64_vector immediate_vectors[] = {
	{ "addq $127, %rax", "48 83 C0 7F", "ADD r/m64,imm8 = REX.W 83 /0 ib; 127 is the largest imm8" },
	{ "addq $128, %rax", "48 05 80 00 00 00", "128 is not an imm8: ADD RAX,imm32 = REX.W 05 id" },
	{ "addq $-128, %rax", "48 83 C0 80", "smallest imm8" },
	{ "addq $-129, %rax", "48 05 7F FF FF FF", "not an imm8: REX.W 05 id, imm32 0xFFFFFF7F" },
	{ "addq $0x7fffffff, %rax", "48 05 FF FF FF 7F", "largest sign-extended imm32" },
	{ "addq $-0x80000000, %rax", "48 05 00 00 00 80", "smallest imm32" },
	{ "addq $0xfffffffffffffff0, %rsp", "48 83 C4 F0", "the same value as -16 (the number wraps to 64 bits): imm8 F0, ModRM 11 000 100" },
	{ "xorl $0x80000000, %eax", "35 00 00 00 80", "a 32-bit operation takes 0..2^32-1: XOR EAX,imm32 = 35 id" },
	{ "andl $0xffffffff, %eax", "83 E0 FF", "2^32-1 is -1 in 32 bits: 83 /4 ib" },
	{ "addl $0xffffff80, (%rdi)", "83 07 80", "83 /0 ib: the same value as -128 in 32 bits" },
	{ "addl $0xffffff7f, %eax", "05 7F FF FF FF", "05 id: -129 in 32 bits does not fit in 8" },
	{ "movl $-1, %eax", "B8 FF FF FF FF", "MOV r32,imm32 = B8+rd id" },
	{ "movl $0xffffffff, %eax", "B8 FF FF FF FF", "the same 32 bits" },
	{ "movl $0x12345678, %r9d", "41 B9 78 56 34 12", "B8+1 with REX.B" },
	{ "movl $5, (%rax)", "C7 00 05 00 00 00", "MOV r/m32,imm32 = C7 /0 id" },
	{ "movw $0xBFFF, %ax", "66 B8 FF BF", "a 16-bit operation takes 0..65535: MOV r16,imm16 = 66 B8+rw iw" },
	{ "movw $-1, (%rax)", "66 C7 00 FF FF", "MOV r/m16,imm16 = 66 C7 /0 iw" },
	{ "addw $0xffff, %ax", "66 83 C0 FF", "65535 is -1 in 16 bits: 66 83 /0 ib" },
	{ "addw $0xff80, %cx", "66 83 C1 80", "the same value as -128 in 16 bits" },
	{ "addw $0xff7f, %cx", "66 81 C1 7F FF", "66 81 /0 iw: -129 in 16 bits does not fit in 8" },
	{ "orw $0xffff, %cx", "66 83 C9 FF", "66 83 /1 ib" },
	{ "orl $0xffffffff, %ecx", "83 C9 FF", "83 /1 ib" },
	{ "andw $0xfff0, %cx", "66 83 E1 F0", "66 83 /4 ib" },
	{ "subw $0xffff, %cx", "66 83 E9 FF", "66 83 /5 ib" },
	{ "subl $0xffffffff, %ecx", "83 E9 FF", "83 /5 ib" },
	{ "xorw $0xffff, %cx", "66 83 F1 FF", "66 83 /6 ib" },
	{ "xorl $0xffffffff, %ecx", "83 F1 FF", "83 /6 ib" },
	{ "cmpw $0xffff, %cx", "66 83 F9 FF", "66 83 /7 ib" },
	{ "cmpl $0xffffffff, %ecx", "83 F9 FF", "83 /7 ib" },
	{ "imulw $0xffff, %cx, %dx", "66 6B D1 FF", "66 6B /r ib: reg=dx(2) rm=cx(1)" },
	{ "imull $0xffffffff, %ecx, %edx", "6B D1 FF", "6B /r ib" },
	{ "imull $0xffffff7f, %ecx, %edx", "69 D1 7F FF FF FF", "69 /r id" },
	{ "testl $0xffffffff, %ecx", "F7 C1 FF FF FF FF", "TEST has no form with an imm8 of a wider operation" },
	{ "addw $-1, %ax", "66 83 C0 FF", "66 83 /0 ib" },
	{ "andb $0xFF, %al", "24 FF", "AND AL,imm8 = 24 ib; 255 accepted for an 8-bit operation" },
	{ "addb $-128, %al", "04 80", "ADD AL,imm8 = 04 ib" },
	{ "movb $255, %cl", "B1 FF", "MOV r8,imm8 = B0+rb; cl=1" },
	{ "movb $7, (%rax)", "C6 00 07", "MOV r/m8,imm8 = C6 /0 ib" },
	{ "movabsq $0x123456789abcdef0, %rax", "48 B8 F0 DE BC 9A 78 56 34 12", "MOV r64,imm64 = REX.W B8+rd io" },
	{ "movabsq $-1, %r15", "49 BF FF FF FF FF FF FF FF FF", "REX.W+B, B8+7" },
	{ "movq $-1, %rax", "48 C7 C0 FF FF FF FF", "MOV r/m64,imm32 sign-extended" },
	{ "movq $0x7fffffff, %rax", "48 C7 C0 FF FF FF 7F", "the largest imm32 of a 64-bit operation" },
	{ "movq $-0x80000000, %rax", "48 C7 C0 00 00 00 80", "the smallest" },
	{ "shlq $63, %rax", "48 C1 E0 3F", "SHL r/m64,imm8 = REX.W C1 /4 ib" },
	{ "shlq $255, %rax", "48 C1 E0 FF", "the count byte is taken as written" },
	{ "testl $0xFF, (%rax)", "F7 00 FF 00 00 00", "TEST r/m32,imm32 = F7 /0 id" },
	{ "testb $1, %al", "A8 01", "TEST AL,imm8 = A8 ib" },
	{ "testq $-1, %rax", "48 A9 FF FF FF FF", "TEST RAX,imm32 = REX.W A9 id" },
	{ "imulq $5, %rbx, %rax", "48 6B C3 05", "IMUL r64,r/m64,imm8 = REX.W 6B /r ib; reg=rax rm=rbx" },
	{ "imulq $1000, %rbx, %rax", "48 69 C3 E8 03 00 00", "REX.W 69 /r id" },
	{ "imulw $1000, %bx, %ax", "66 69 C3 E8 03", "66 69 /r iw" },
	{ "imull $-3, (%rax), %ecx", "6B 08 FD", "6B /r ib: reg=ecx(1) rm=(rax): ModRM 00 001 000" },
};

/*
 * The arithmetic and logic instructions in their register, memory and immediate forms.
 */
static const struct x64_vector alu_vectors[] = {
	{ "addq %rcx, %rdx", "48 01 CA", "ADD r/m64,r64 = REX.W 01 /r; reg=rcx(1) rm=rdx(2): ModRM 11 001 010" },
	{ "addq (%rax), %rdx", "48 03 10", "ADD r64,r/m64 = REX.W 03 /r; reg=rdx(2) rm=(rax): ModRM 00 010 000" },
	{ "addq %rcx, (%rax)", "48 01 08", "01 /r with a memory destination: ModRM 00 001 000" },
	{ "addq $8, %rsp", "48 83 C4 08", "83 /0 ib; ModRM 11 000 100" },
	{ "orq %rcx, %rdx", "48 09 CA", "OR = 09 /r" },
	{ "orq $1, %rax", "48 83 C8 01", "OR /1: ModRM 11 001 000" },
	{ "andq %rcx, %rdx", "48 21 CA", "AND = 21 /r" },
	{ "andq $15, %rax", "48 83 E0 0F", "AND /4: ModRM 11 100 000" },
	{ "subq %rcx, %rdx", "48 29 CA", "SUB = 29 /r" },
	{ "subq $8, %rsp", "48 83 EC 08", "SUB /5: ModRM 11 101 100" },
	{ "xorq %rcx, %rdx", "48 31 CA", "XOR = 31 /r" },
	{ "xorq $1, %rax", "48 83 F0 01", "XOR /6: ModRM 11 110 000" },
	{ "cmpq %rcx, %rdx", "48 39 CA", "CMP = 39 /r" },
	{ "cmpq $0, %rax", "48 83 F8 00", "CMP /7: ModRM 11 111 000" },
	{ "cmpq (%rax), %rdx", "48 3B 10", "CMP r64,r/m64 = 3B /r" },
	{ "addl %ecx, %edx", "01 CA", "no REX for 32 bit with low registers" },
	{ "addl (%r8), %r9d", "45 03 08", "REX.R+B; reg=r9(1) rm=(r8): ModRM 00 001 000" },
	{ "subl $1, %eax", "83 E8 01", "83 /5 ib; ModRM 11 101 000" },
	{ "cmpl $100, (%rdi)", "83 3F 64", "83 /7 ib; ModRM 00 111 111" },
	{ "addw %cx, %dx", "66 01 CA", "operand-size prefix 66, 01 /r" },
	{ "addw (%rax), %dx", "66 03 10", "66 03 /r" },
	{ "subw $3, (%rax)", "66 83 28 03", "66 83 /5 ib; ModRM 00 101 000" },
	{ "xorb %cl, %dl", "30 CA", "XOR r/m8,r8 = 30 /r" },
	{ "orb %cl, (%rax)", "08 08", "OR = 08 /r" },
	{ "andb (%rax), %cl", "22 08", "AND r8,r/m8 = 22 /r" },
	{ "cmpb $5, (%rdi)", "80 3F 05", "CMP r/m8,imm8 = 80 /7 ib" },
	{ "testl %eax, %eax", "85 C0", "TEST r/m32,r32 = 85 /r" },
	{ "testb %al, %al", "84 C0", "TEST r/m8,r8 = 84 /r" },
	{ "testw %ax, %ax", "66 85 C0", "66 85 /r" },
	{ "subb $1, %al", "2C 01", "SUB AL,imm8 = 2C ib" },
	{ "andw $1, %ax", "66 83 E0 01", "66 83 /4 ib; ModRM 11 100 000" },
	{ "orw %cx, %dx", "66 09 CA", "66 09 /r; reg=cx(1) rm=dx(2)" },
	{ "xorw $1, %ax", "66 83 F0 01", "66 83 /6 ib; ModRM 11 110 000" },
	{ "cmpw $1, %ax", "66 83 F8 01", "66 83 /7 ib; ModRM 11 111 000" },
};

/*
 * Shifts, multiplication, division and the one-operand arithmetic instructions.
 */
static const struct x64_vector shift_vectors[] = {
	{ "shrb $1, %al", "D0 E8", "SHR r/m8,1 = D0 /5; ModRM 11 101 000" },
	{ "shrw $1, %ax", "66 D1 E8", "66 D1 /5" },
	{ "sarw $1, %ax", "66 D1 F8", "66 D1 /7" },
	{ "sarl $1, %eax", "D1 F8", "D1 /7; ModRM 11 111 000" },
	{ "shlq $3, %rax", "48 C1 E0 03", "SHL r/m64,imm8 = REX.W C1 /4 ib; ModRM 11 100 000" },
	{ "shrq $3, %rax", "48 C1 E8 03", "SHR = /5: ModRM 11 101 000" },
	{ "sarq $3, %rax", "48 C1 F8 03", "SAR = /7: ModRM 11 111 000" },
	{ "shlq $1, %rax", "48 D1 E0", "a shift by one has its own opcode: REX.W D1 /4" },
	{ "shlq %cl, %rax", "48 D3 E0", "SHL r/m64,CL = REX.W D3 /4" },
	{ "shrq %cl, %rdx", "48 D3 EA", "/5, rm=rdx(2): ModRM 11 101 010" },
	{ "sarq %cl, (%rsp)", "48 D3 3C 24", "/7 with rsp base: ModRM 00 111 100, SIB 24" },
	{ "shll $5, %eax", "C1 E0 05", "no REX" },
	{ "shrl %cl, %r9d", "41 D3 E9", "REX.B; ModRM 11 101 001" },
	{ "shlw $2, %ax", "66 C1 E0 02", "operand size prefix" },
	{ "sarb $1, %al", "D0 F8", "SAR r/m8,1 = D0 /7" },
	{ "shlb %cl, (%rax)", "D2 20", "SHL r/m8,CL = D2 /4: ModRM 00 100 000" },
	{ "imulq %rbx, %rax", "48 0F AF C3", "IMUL r64,r/m64 = REX.W 0F AF /r; reg=rax rm=rbx" },
	{ "imulq (%rcx), %r8", "4C 0F AF 01", "REX.W+R; reg=r8(000) rm=(rcx): ModRM 00 000 001" },
	{ "imull %ebx, %eax", "0F AF C3", "0F AF /r" },
	{ "imulw %bx, %ax", "66 0F AF C3", "66 0F AF /r" },
	{ "idivq %rcx", "48 F7 F9", "IDIV r/m64 = REX.W F7 /7: ModRM 11 111 001" },
	{ "idivl (%rax)", "F7 38", "F7 /7: ModRM 00 111 000" },
	{ "divq %rcx", "48 F7 F1", "DIV = F7 /6: ModRM 11 110 001" },
	{ "divl %r9d", "41 F7 F1", "REX.B; ModRM 11 110 001" },
	{ "cltd", "99", "CDQ = 99" },
	{ "cqto", "48 99", "CQO = REX.W 99" },
	{ "negq %rax", "48 F7 D8", "NEG r/m64 = REX.W F7 /3: ModRM 11 011 000" },
	{ "negl %eax", "F7 D8", "F7 /3" },
	{ "negw %ax", "66 F7 D8", "66 F7 /3" },
	{ "negb %al", "F6 D8", "F6 /3" },
	{ "notq %rax", "48 F7 D0", "NOT = F7 /2: ModRM 11 010 000" },
	{ "notl (%rax)", "F7 10", "F7 /2: ModRM 00 010 000" },
	{ "notb %cl", "F6 D1", "F6 /2: ModRM 11 010 001" },
	{ "notw %r9w", "66 41 F7 D1", "66 then REX.B" },
};

/*
 * Sign and zero extending moves, address loads, push and pop.
 */
static const struct x64_vector movsx_vectors[] = {
	{ "movsbw %al, %bx", "66 0F BE D8", "MOVSX r16,r/m8 = 66 0F BE /r; reg=bx(3) rm=al(0): ModRM 11 011 000" },
	{ "movsbl %al, %ebx", "0F BE D8", "0F BE /r" },
	{ "movsbq %al, %rbx", "48 0F BE D8", "REX.W 0F BE /r" },
	{ "movswl %ax, %ebx", "0F BF D8", "MOVSX r32,r/m16 = 0F BF /r" },
	{ "movswq %ax, %rbx", "48 0F BF D8", "REX.W 0F BF /r" },
	{ "movslq %eax, %rbx", "48 63 D8", "MOVSXD r64,r/m32 = REX.W 63 /r" },
	{ "movzbw %al, %bx", "66 0F B6 D8", "MOVZX r16,r/m8 = 66 0F B6 /r" },
	{ "movzbl %al, %ebx", "0F B6 D8", "0F B6 /r" },
	{ "movzbq %al, %rbx", "48 0F B6 D8", "REX.W 0F B6 /r" },
	{ "movzwl %ax, %ebx", "0F B7 D8", "MOVZX r32,r/m16 = 0F B7 /r" },
	{ "movzwq %ax, %rbx", "48 0F B7 D8", "REX.W 0F B7 /r" },
	{ "movzbl (%rax), %ecx", "0F B6 08", "memory source: ModRM 00 001 000" },
	{ "movsbq (%r12), %r9", "4D 0F BE 0C 24", "REX.W+R+B; reg=r9(1) base r12 needs SIB: ModRM 00 001 100, SIB 24" },
	{ "movslq 8(%rsp), %rdx", "48 63 54 24 08", "reg=rdx(2): ModRM 01 010 100, SIB 24, disp8" },
	{ "movswq %r8w, %r9", "4D 0F BF C8", "REX.W+R+B; reg=r9(1) rm=r8w(0): ModRM 11 001 000" },
	{ "movzbl %dil, %r10d", "44 0F B6 D7", "the byte register dil needs a REX (here R): reg=r10(2) rm=dil(7)" },
	{ "movzx %al, %cx", "66 0F B6 C8", "MOVZX r16,r/m8: reg=cx(1) rm=al(0): ModRM 11 001 000" },
	{ "movzx %al, %ecx", "0F B6 C8", "0F B6 /r" },
	{ "movzx %al, %rcx", "48 0F B6 C8", "REX.W 0F B6 /r" },
	{ "movzx %ax, %ecx", "0F B7 C8", "0F B7 /r: the source register gives the word" },
	{ "movzx %ax, %rcx", "48 0F B7 C8", "REX.W 0F B7 /r" },
	{ "movzx %ah, %ecx", "0F B6 CC", "ah is register 4 with no REX: ModRM 11 001 100" },
	{ "movzx %sil, %eax", "40 0F B6 C6", "sil needs a REX: ModRM 11 000 110" },
	{ "movzx (%rax), %cx", "66 0F B6 08", "a word takes only a byte from memory" },
	{ "movsx %al, %cx", "66 0F BE C8", "MOVSX r16,r/m8 = 66 0F BE /r" },
	{ "movsx %al, %ecx", "0F BE C8", "0F BE /r" },
	{ "movsx %al, %rcx", "48 0F BE C8", "REX.W 0F BE /r" },
	{ "movsx %ax, %ecx", "0F BF C8", "0F BF /r" },
	{ "movsx %ax, %rcx", "48 0F BF C8", "REX.W 0F BF /r" },
	{ "movsx %eax, %rcx", "48 63 C8", "a doubleword source is MOVSXD = REX.W 63 /r" },
	{ "movsx %r9b, %r10d", "45 0F BE D1", "REX.R and REX.B: reg=r10(2) rm=r9(1): ModRM 11 010 001" },
	{ "movsxd (%rax), %rcx", "48 63 08", "the name of the manual: REX.W 63 /r, ModRM 00 001 000" },
	{ "leaq (%rax), %rbx", "48 8D 18", "LEA r64,m = REX.W 8D /r" },
	{ "leal 4(%rax,%rcx,2), %edx", "8D 54 48 04", "LEA r32,m = 8D /r: ModRM 01 010 100, SIB 01 001 000, disp8" },
	{ "pushq %r15", "41 57", "50+7 with REX.B" },
	{ "popq %r8", "41 58", "58+0 with REX.B" },
};

/*
 * Indirect calls and jumps.
 */
static const struct x64_vector branch_vectors[] = {
	{ "jmp *8(%rax)", "FF 60 08", "JMP r/m64 = FF /4; ModRM 01 100 000, disp8" },
	{ "call *(%rax)", "FF 10", "CALL r/m64 = FF /2; ModRM 00 010 000" },
	{ "call *16(%r12)", "41 FF 54 24 10", "REX.B; ModRM 01 010 100, SIB 24, disp8" },
	{ "jmp *%r15", "41 FF E7", "FF /4; REX.B; ModRM 11 100 111" },
};

/*
 * SETcc with each condition and each alias of it.
 */
static const struct x64_vector setcc_vectors[] = {
	{ "seto %al", "0F 90 C0", "SETcc r/m8 = 0F 90+cc /0; cc o=0000" },
	{ "setno %al", "0F 91 C0", "cc no=0001" },
	{ "setb %al", "0F 92 C0", "cc b=0010" },
	{ "setae %al", "0F 93 C0", "cc ae=0011" },
	{ "sete %al", "0F 94 C0", "cc e=0100" },
	{ "setne %al", "0F 95 C0", "cc ne=0101" },
	{ "setbe %al", "0F 96 C0", "cc be=0110" },
	{ "seta %al", "0F 97 C0", "cc a=0111" },
	{ "sets %al", "0F 98 C0", "cc s=1000" },
	{ "setns %al", "0F 99 C0", "cc ns=1001" },
	{ "setp %al", "0F 9A C0", "cc p=1010" },
	{ "setnp %al", "0F 9B C0", "cc np=1011" },
	{ "setl %al", "0F 9C C0", "cc l=1100" },
	{ "setge %al", "0F 9D C0", "cc ge=1101" },
	{ "setle %al", "0F 9E C0", "cc le=1110" },
	{ "setg %al", "0F 9F C0", "cc g=1111" },
	{ "setz %al", "0F 94 C0", "z is e" },
	{ "setnz %al", "0F 95 C0", "nz is ne" },
	{ "setc %al", "0F 92 C0", "c is b" },
	{ "setnc %al", "0F 93 C0", "nc is ae" },
	{ "setnae %al", "0F 92 C0", "nae is b" },
	{ "setnb %al", "0F 93 C0", "nb is ae" },
	{ "setna %al", "0F 96 C0", "na is be" },
	{ "setnbe %al", "0F 97 C0", "nbe is a" },
	{ "setpe %al", "0F 9A C0", "pe is p" },
	{ "setpo %al", "0F 9B C0", "po is np" },
	{ "setnge %al", "0F 9C C0", "nge is l" },
	{ "setnl %al", "0F 9D C0", "nl is ge" },
	{ "setng %al", "0F 9E C0", "ng is le" },
	{ "setnle %al", "0F 9F C0", "nle is g" },
	{ "sete (%rax)", "0F 94 00", "memory destination: ModRM 00 000 000" },
	{ "setne %r8b", "41 0F 95 C0", "REX.B" },
	{ "setl %dil", "40 0F 9C C7", "dil needs a REX; ModRM 11 000 111" },
};

/*
 * The scalar SSE instructions, the moves between XMM and general registers, and the XMM registers 8 to 15.
 */
static const struct x64_vector sse_vectors[] = {
	{ "movss %xmm0, %xmm1", "F3 0F 10 C8", "MOVSS xmm1,xmm2/m32 = F3 0F 10 /r; reg=xmm1(1) rm=xmm0(0): ModRM 11 001 000" },
	{ "movss (%rax), %xmm1", "F3 0F 10 08", "load: ModRM 00 001 000" },
	{ "movss %xmm1, (%rax)", "F3 0F 11 08", "MOVSS m32,xmm1 = F3 0F 11 /r" },
	{ "movss %xmm9, 4(%rsp)", "F3 44 0F 11 4C 24 04", "REX.R; ModRM 01 001 100, SIB 24, disp8" },
	{ "movsd %xmm0, %xmm1", "F2 0F 10 C8", "MOVSD = F2 0F 10 /r" },
	{ "movsd (%rax), %xmm9", "F2 44 0F 10 08", "REX.R" },
	{ "movsd %xmm9, (%rax)", "F2 44 0F 11 08", "F2 0F 11 /r" },
	{ "movaps %xmm0, %xmm1", "0F 28 C8", "MOVAPS xmm1,xmm2/m128 = 0F 28 /r" },
	{ "movaps %xmm1, (%rsp)", "0F 29 0C 24", "MOVAPS m128,xmm1 = 0F 29 /r: ModRM 00 001 100, SIB 24" },
	{ "movaps (%rax), %xmm15", "44 0F 28 38", "REX.R; reg=xmm15(111): ModRM 00 111 000" },
	{ "movaps %xmm8, %xmm15", "45 0F 28 F8", "REX.R+B; reg=xmm15(7) rm=xmm8(0): ModRM 11 111 000" },
	{ "addss %xmm1, %xmm0", "F3 0F 58 C1", "ADDSS = F3 0F 58 /r; reg=xmm0 rm=xmm1: ModRM 11 000 001" },
	{ "addsd %xmm1, %xmm0", "F2 0F 58 C1", "ADDSD = F2 0F 58 /r" },
	{ "subss %xmm1, %xmm0", "F3 0F 5C C1", "SUBSS = F3 0F 5C" },
	{ "subsd %xmm1, %xmm0", "F2 0F 5C C1", "SUBSD = F2 0F 5C" },
	{ "mulss %xmm1, %xmm0", "F3 0F 59 C1", "MULSS = F3 0F 59" },
	{ "mulsd %xmm1, %xmm0", "F2 0F 59 C1", "MULSD = F2 0F 59" },
	{ "divss %xmm1, %xmm0", "F3 0F 5E C1", "DIVSS = F3 0F 5E" },
	{ "divsd %xmm1, %xmm0", "F2 0F 5E C1", "DIVSD = F2 0F 5E" },
	{ "addsd (%rax), %xmm10", "F2 44 0F 58 10", "REX.R; reg=xmm10(2)" },
	{ "divss %xmm8, %xmm9", "F3 45 0F 5E C8", "REX.R+B; reg=xmm9(1) rm=xmm8(0)" },
	{ "ucomiss %xmm1, %xmm0", "0F 2E C1", "UCOMISS = 0F 2E /r" },
	{ "ucomisd %xmm1, %xmm0", "66 0F 2E C1", "UCOMISD = 66 0F 2E /r" },
	{ "ucomisd (%rax), %xmm9", "66 44 0F 2E 08", "66 then REX.R" },
	{ "xorps %xmm0, %xmm0", "0F 57 C0", "XORPS = 0F 57 /r" },
	{ "xorps %xmm15, %xmm8", "45 0F 57 C7", "REX.R+B; reg=xmm8(0) rm=xmm15(7)" },
	{ "movd %edi, %xmm0", "66 0F 6E C7", "MOVD xmm,r/m32 = 66 0F 6E /r; reg=xmm0 rm=edi(7)" },
	{ "movd %r9d, %xmm9", "66 45 0F 6E C9", "66, then REX.R+B" },
	{ "movd %rdi, %xmm1", "66 48 0F 6E CF", "a 64-bit register: REX.W" },
	{ "movd %r8, %xmm10", "66 4D 0F 6E D0", "REX.W+R+B; reg=xmm10(2) rm=r8(0)" },
	{ "movd %xmm0, %edi", "66 0F 7E C7", "MOVD r/m32,xmm = 66 0F 7E /r; reg=xmm0 rm=edi" },
	{ "movd %xmm9, %r9d", "66 45 0F 7E C9", "REX.R+B" },
	{ "movd %xmm1, %rdi", "66 48 0F 7E CF", "REX.W 0F 7E /r" },
	{ "movd (%rax), %xmm3", "66 0F 6E 18", "memory is 32 bits wide: no REX.W" },
	{ "movd %xmm3, 8(%r12)", "66 41 0F 7E 5C 24 08", "REX.B; ModRM 01 011 100, SIB 24, disp8" },
	{ "movups (%rdi), %xmm1", "0F 10 0F", "MOVUPS xmm1,xmm2/m128 = 0F 10 /r" },
	{ "movups %xmm1, (%rdi)", "0F 11 0F", "MOVUPS xmm2/m128,xmm1 = 0F 11 /r" },
	{ "movups %xmm1, %xmm2", "0F 10 D1", "between registers, the load form: reg=xmm2 rm=xmm1" },
	{ "movupd (%rdi), %xmm1", "66 0F 10 0F", "MOVUPD = 66 0F 10 /r" },
	{ "movupd %xmm1, (%rdi)", "66 0F 11 0F", "66 0F 11 /r" },
	{ "movupd %xmm9, %xmm2", "66 41 0F 10 D1", "66 then REX.B" },
	{ "movapd (%rdi), %xmm1", "66 0F 28 0F", "MOVAPD = 66 0F 28 /r" },
	{ "movapd %xmm1, (%rdi)", "66 0F 29 0F", "66 0F 29 /r" },
	{ "movapd %xmm1, %xmm10", "66 44 0F 28 D1", "REX.R; reg=xmm10(2) rm=xmm1" },
	{ "movdqa (%rdi), %xmm1", "66 0F 6F 0F", "MOVDQA = 66 0F 6F /r" },
	{ "movdqa %xmm1, (%rdi)", "66 0F 7F 0F", "66 0F 7F /r" },
	{ "movdqa %xmm1, %xmm2", "66 0F 6F D1", "between registers, the load form" },
	{ "orps %xmm1, %xmm0", "0F 56 C1", "ORPS = 0F 56 /r" },
	{ "orpd %xmm1, %xmm0", "66 0F 56 C1", "ORPD = 66 0F 56 /r" },
	{ "orpd 16(%r13), %xmm9", "66 45 0F 56 4D 10", "REX.R+B; ModRM 01 001 101, disp8" },
	{ "andps %xmm1, %xmm0", "0F 54 C1", "ANDPS = 0F 54 /r" },
	{ "andpd %xmm1, %xmm0", "66 0F 54 C1", "ANDPD = 66 0F 54 /r" },
	{ "andnps %xmm1, %xmm0", "0F 55 C1", "ANDNPS = 0F 55 /r" },
	{ "andnpd %xmm1, %xmm0", "66 0F 55 C1", "ANDNPD = 66 0F 55 /r" },
	{ "xorpd %xmm1, %xmm0", "66 0F 57 C1", "XORPD = 66 0F 57 /r" },
	{ "cvtsi2ssl %eax, %xmm0", "F3 0F 2A C0", "CVTSI2SS xmm,r/m32 = F3 0F 2A /r" },
	{ "cvtsi2ssq %rax, %xmm0", "F3 48 0F 2A C0", "F3 REX.W 0F 2A /r" },
	{ "cvtsi2sdl %eax, %xmm0", "F2 0F 2A C0", "F2 0F 2A /r" },
	{ "cvtsi2sdq %rax, %xmm0", "F2 48 0F 2A C0", "F2 REX.W 0F 2A /r" },
	{ "cvtsi2sdq (%rax), %xmm1", "F2 48 0F 2A 08", "memory source" },
	{ "cvttss2sil %xmm0, %eax", "F3 0F 2C C0", "CVTTSS2SI r32,xmm/m32 = F3 0F 2C /r; reg=eax rm=xmm0" },
	{ "cvttss2siq %xmm0, %rax", "F3 48 0F 2C C0", "F3 REX.W 0F 2C /r" },
	{ "cvttsd2sil %xmm0, %eax", "F2 0F 2C C0", "F2 0F 2C /r" },
	{ "cvttsd2siq %xmm0, %rax", "F2 48 0F 2C C0", "F2 REX.W 0F 2C /r" },
	{ "cvttsd2siq %xmm9, %r10", "F2 4D 0F 2C D1", "REX.W+R+B; reg=r10(2) rm=xmm9(1)" },
	{ "cvtss2sd %xmm1, %xmm0", "F3 0F 5A C1", "CVTSS2SD = F3 0F 5A /r" },
	{ "cvtsd2ss %xmm1, %xmm0", "F2 0F 5A C1", "CVTSD2SS = F2 0F 5A /r" },
	{ "cvtss2sd (%rax), %xmm0", "F3 0F 5A 00", "memory source" },
	{ "movq %xmm0, %rax", "66 48 0F 7E C0", "MOVQ r/m64,xmm = 66 REX.W 0F 7E /r; reg=xmm0 rm=rax" },
	{ "movq %rax, %xmm0", "66 48 0F 6E C0", "MOVQ xmm,r/m64 = 66 REX.W 0F 6E /r" },
	{ "movq %rax, %xmm15", "66 4C 0F 6E F8", "REX.W+R; reg=xmm15(7) rm=rax(0): ModRM 11 111 000" },
};

/*
 * The x87 instructions: memory forms by ModRM extension and register forms by the added register number.
 */
static const struct x64_vector x87_vectors[] = {
	{ "flds (%rax)", "D9 00", "FLD m32 = D9 /0: ModRM 00 000 000" },
	{ "fldl (%rax)", "DD 00", "FLD m64 = DD /0" },
	{ "fldt (%rax)", "DB 28", "FLD m80 = DB /5: ModRM 00 101 000" },
	{ "fstps (%rax)", "D9 18", "FSTP m32 = D9 /3: ModRM 00 011 000" },
	{ "fstpl (%rax)", "DD 18", "FSTP m64 = DD /3" },
	{ "fstpt (%rax)", "DB 38", "FSTP m80 = DB /7: ModRM 00 111 000" },
	{ "fildl (%rax)", "DB 00", "FILD m32 = DB /0" },
	{ "fildq (%rax)", "DF 28", "FILD m64 = DF /5" },
	{ "fistpl (%rax)", "DB 18", "FISTP m32 = DB /3" },
	{ "fistpq (%rax)", "DF 38", "FISTP m64 = DF /7" },
	{ "fadd %st(1), %st", "D8 C1", "FADD ST(0),ST(i) = D8 C0+i" },
	{ "fsub %st(2), %st", "D8 E2", "FSUB ST(0),ST(i) = D8 E0+i" },
	{ "fmul %st(3), %st", "D8 CB", "FMUL ST(0),ST(i) = D8 C8+i" },
	{ "fdiv %st(1), %st", "D8 F1", "FDIV ST(0),ST(i) = D8 F0+i" },
	{ "fchs", "D9 E0", "FCHS = D9 E0" },
	{ "fucomip %st(1), %st", "DF E9", "FUCOMIP ST(0),ST(i) = DF E8+i" },
	{ "fstp %st(0)", "DD D8", "FSTP ST(i) = DD D8+i" },
	{ "fstp %st", "DD D8", "%st is %st(0)" },
	{ "fstp %st(1)", "DD D9", "DD D8+1" },
	{ "fld %st(0)", "D9 C0", "FLD ST(i) = D9 C0+i" },
	{ "fld %st(2)", "D9 C2", "D9 C0+2" },
	{ "fnstcw (%rsp)", "D9 3C 24", "FNSTCW m2byte = D9 /7: ModRM 00 111 100, SIB 24" },
	{ "fldcw 4(%rbp)", "D9 6D 04", "FLDCW m2byte = D9 /5: ModRM 01 101 101, disp8" },
	{ "fnstenv (%rax)", "D9 30", "FNSTENV m28byte = D9 /6: ModRM 00 110 000" },
	{ "fnstenv -28(%rbp)", "D9 75 E4", "FNSTENV m28byte = D9 /6: ModRM 01 110 101, disp8 -28" },
	{ "fnstenv (%r8)", "41 D9 30", "REX.B; FNSTENV m28byte = D9 /6: ModRM 00 110 000" },
	{ "fnstenv (%rsp)", "D9 34 24", "FNSTENV m28byte = D9 /6: ModRM 00 110 100, SIB 24" },
	{ "fldenv (%rax)", "D9 20", "FLDENV m28byte = D9 /4: ModRM 00 100 000" },
	{ "fldenv -28(%rbp)", "D9 65 E4", "FLDENV m28byte = D9 /4: ModRM 01 100 101, disp8 -28" },
	{ "fldenv (%r8)", "41 D9 20", "REX.B; FLDENV m28byte = D9 /4: ModRM 00 100 000" },
	{ "fldenv (%rsp)", "D9 24 24", "FLDENV m28byte = D9 /4: ModRM 00 100 100, SIB 24" },
	{ "fnclex", "DB E2", "FNCLEX = DB E2, without the FWAIT of FCLEX" },
	{ "flds (%r8)", "41 D9 00", "REX.B" },
	{ "fldt 16(%r9,%r10,2)", "43 DB 6C 51 10", "REX.X+B = 0100 0011; DB /5: ModRM 01 101 100, SIB 01 010 001, disp8 10" },
	{ "fadd %st(7), %st", "D8 C7", "the largest register number" },
};

/*
 * The LOCK prefix, the exchange instructions, the fence and the segment override of thread-local storage.
 */
static const struct x64_vector atomic_vectors[] = {
	{ "lock xaddl %eax, (%rdi)", "F0 0F C1 07", "LOCK = F0; XADD r/m32,r32 = 0F C1 /r; reg=eax rm=(rdi): ModRM 00 000 111" },
	{ "lock xaddq %rcx, (%rdi)", "F0 48 0F C1 0F", "F0 first, then REX.W; ModRM 00 001 111" },
	{ "lock xaddb %al, (%rdi)", "F0 0F C0 07", "XADD r/m8,r8 = 0F C0 /r" },
	{ "lock xaddw %ax, (%rdi)", "66 F0 0F C1 07", "the operand-size prefix before LOCK" },
	{ "lock cmpxchgl %ecx, (%rdi)", "F0 0F B1 0F", "CMPXCHG r/m32,r32 = 0F B1 /r" },
	{ "lock cmpxchgq %rcx, (%rdi)", "F0 48 0F B1 0F", "REX.W 0F B1 /r" },
	{ "lock cmpxchgb %cl, (%rdi)", "F0 0F B0 0F", "CMPXCHG r/m8,r8 = 0F B0 /r" },
	{ "lock cmpxchgw %cx, (%rdi)", "66 F0 0F B1 0F", "66 before LOCK" },
	{ "xchgl %eax, (%rdi)", "87 07", "XCHG r/m32,r32 = 87 /r (locked by the processor itself)" },
	{ "xchgq %rax, (%rdi)", "48 87 07", "REX.W 87 /r" },
	{ "xchgb %al, (%rdi)", "86 07", "XCHG r/m8,r8 = 86 /r" },
	{ "xchgw %ax, (%rdi)", "66 87 07", "66 87 /r" },
	{ "lock xchgl %eax, (%rdi)", "F0 87 07", "LOCK is allowed on XCHG with a memory operand" },
	{ "lock addl $1, (%rdi)", "F0 83 07 01", "LOCK ADD r/m32,imm8 = F0 83 /0 ib" },
	{ "lock addq %rax, (%rdi)", "F0 48 01 07", "F0 REX.W 01 /r" },
	{ "lock subl $1, (%rdi)", "F0 83 2F 01", "83 /5: ModRM 00 101 111" },
	{ "lock andl $-2, (%rdi)", "F0 83 27 FE", "83 /4: ModRM 00 100 111" },
	{ "lock orl $4, (%rdi)", "F0 83 0F 04", "83 /1: ModRM 00 001 111" },
	{ "lock xorl $1, (%rdi)", "F0 83 37 01", "83 /6: ModRM 00 110 111" },
	{ "lock addb %cl, 8(%rsp)", "F0 00 4C 24 08", "00 /r; ModRM 01 001 100, SIB 24, disp8" },
	{ "mfence", "0F AE F0", "MFENCE = 0F AE F0" },
	{ "cpuid", "0F A2", "CPUID = 0F A2" },
	{ "rdtsc", "0F 31", "RDTSC = 0F 31" },
	{ "xgetbv", "0F 01 D0", "XGETBV = 0F 01 D0" },
	{ "cld", "FC", "CLD = FC" },
	{ "std", "FD", "STD = FD" },
	{ "movsb", "A4", "MOVSB = A4" },
	{ "movsw", "66 A5", "MOVSW = 66 A5" },
	{ "movsl", "A5", "MOVSD (AT&T movsl) = A5" },
	{ "movsq", "48 A5", "MOVSQ = REX.W A5" },
	{ "stosb", "AA", "STOSB = AA" },
	{ "stosl", "AB", "STOSD (AT&T stosl) = AB" },
	{ "stosq", "48 AB", "STOSQ = REX.W AB" },
	{ "rep movsb", "F3 A4", "REP = F3 before the string instruction" },
	{ "rep movsl", "F3 A5", "REP MOVSD" },
	{ "rep stosq", "F3 48 AB", "REP before REX.W" },
	{ "repz cmpsb", "F3 A6", "REPE/REPZ = F3; CMPSB = A6" },
	{ "repne scasb", "F2 AE", "REPNE = F2; SCASB = AE" },
	{ "rep\nmovsb", "F3 A4", "a prefix alone in its statement is its byte" },
	{ "stmxcsr (%rdi)", "0F AE 1F", "STMXCSR m32 = 0F AE /3: ModRM 00 011 111" },
	{ "ldmxcsr 8(%rsp)", "0F AE 54 24 08", "LDMXCSR m32 = 0F AE /2: ModRM 01 010 100, SIB 24, disp8" },
	{ "sqrtsd %xmm1, %xmm0", "F2 0F 51 C1", "SQRTSD xmm1, xmm2/m64 = F2 0F 51 /r" },
	{ "sqrtss (%rax), %xmm2", "F3 0F 51 10", "SQRTSS xmm1, xmm2/m32 = F3 0F 51 /r" },
	{ "jmpq *%rax", "FF E0", "jmpq is jmp: FF /4" },
	{ "callq *%rax", "FF D0", "callq is call: FF /2" },
	{ "movq %fs:0, %rax", "64 48 8B 04 25 00 00 00 00", "segment prefix 64, REX.W, 8B /r, ModRM 00 000 100, SIB 00 100 101, disp32 0" },
	{ "movq %fs:8, %rbx", "64 48 8B 1C 25 08 00 00 00", "reg=rbx(3): ModRM 00 011 100" },
	{ "movq %fs:(%rax), %rbx", "64 48 8B 18", "segment prefix then the ordinary memory operand" },
	{ "movq %rax, %fs:16", "64 48 89 04 25 10 00 00 00", "89 /r with an absolute fs address" },
	{ "movl %fs:4(%rax,%rcx,4), %edx", "64 8B 54 88 04", "64, 8B /r; ModRM 01 010 100, SIB 10 001 000, disp8" },
};

/*
 * The size letters: the second spellings of an instruction, the 16-bit and 32-bit forms of the instructions that are 64
 * bits wide without a prefix, and the size letters of instructions known in other sizes.
 *
 * Values referenced: [SDM2] Vol.2 RET (C3, C2 iw, CB, CA iw), LEAVE (C9), IRET (CF), SYSRET (0F 07), PUSH (50+rw, 6A ib,
 * 68 iw, FF /6), POP (58+rw, 8F /0), PUSHF (9C), POPF (9D), DIV (F6 /6, F7 /6), IDIV (F6 /7, F7 /7), IMUL (F6 /5, F7 /5),
 * LEA (8D /r), NOP (0F 1F /0), CBW/CWDE/CDQE (98), CWD (99), MOVSX and MOVZX (0F BE, 0F BF, 63, 0F B6, 0F B7), SETcc
 * (0F 90+cc), LGDT, LIDT, LTR, FXSAVE, XSAVE, FILD, FISTP, FLDCW, FNSTCW, FNSTSW, FADD, FSUB, FMUL and FDIV pages.
 */
static const struct x64_vector suffix_vectors[] = {
	{ "retq", "C3", "RET is 64 bits wide: C3" },
	{ "ret $8", "C2 08 00", "RET imm16 = C2 iw" },
	{ "retq $0xffff", "C2 FF FF", "the largest imm16" },
	{ "retw", "66 C3", "RET with a 16-bit operand = 66 C3" },
	{ "retw $8", "66 C2 08 00", "66 C2 iw" },
	{ "leave", "C9", "LEAVE = C9" },
	{ "leaveq", "C9", "LEAVE is 64 bits wide" },
	{ "callq *8(%rax)", "FF 50 08", "callq is call: FF /2" },
	{ "iret", "CF", "IRET without a letter is 32 bits wide" },
	{ "iretl", "CF", "IRETD = CF" },
	{ "iretw", "66 CF", "IRET = 66 CF" },
	{ "lret", "CB", "far RET without a letter is 32 bits wide" },
	{ "lretl", "CB", "far RET = CB" },
	{ "lretw", "66 CB", "66 CB" },
	{ "lret $8", "CA 08 00", "far RET imm16 = CA iw" },
	{ "lretl $8", "CA 08 00", "CA iw" },
	{ "lretw $8", "66 CA 08 00", "66 CA iw" },
	{ "lretq $8", "48 CA 08 00", "REX.W CA iw" },
	{ "sysret", "0F 07", "SYSRET without a letter returns to 32-bit code" },
	{ "sysretl", "0F 07", "SYSRET = 0F 07" },
	{ "pushf", "9C", "PUSHF without a letter is 64 bits wide" },
	{ "popf", "9D", "POPF without a letter is 64 bits wide" },
	{ "pushfw", "66 9C", "66 9C" },
	{ "popfw", "66 9D", "66 9D" },
	{ "pushw %cx", "66 51", "PUSH r16 = 66 50+rw; cx=1" },
	{ "pushw %r9w", "66 41 51", "REX.B; r9w (001)" },
	{ "pushw $5", "66 6A 05", "PUSH imm8 = 66 6A ib" },
	{ "pushw $-128", "66 6A 80", "the lowest imm8" },
	{ "pushw $0x1234", "66 68 34 12", "PUSH imm16 = 66 68 iw" },
	{ "pushw 8(%rcx)", "66 FF 71 08", "PUSH r/m16 = 66 FF /6: ModRM 01 110 001, disp8" },
	{ "popw %cx", "66 59", "POP r16 = 66 58+rw" },
	{ "popw %r9w", "66 41 59", "REX.B; r9w (001)" },
	{ "popw 8(%rcx)", "66 8F 41 08", "POP r/m16 = 66 8F /0: ModRM 01 000 001, disp8" },
	{ "divb %sil", "40 F6 F6", "DIV r/m8 = F6 /6; sil needs a REX prefix: ModRM 11 110 110" },
	{ "divb 8(%rcx)", "F6 71 08", "ModRM 01 110 001, disp8" },
	{ "divw %cx", "66 F7 F1", "DIV r/m16 = 66 F7 /6" },
	{ "idivb %al", "F6 F8", "IDIV r/m8 = F6 /7: ModRM 11 111 000" },
	{ "idivw 8(%rcx)", "66 F7 79 08", "IDIV r/m16 = 66 F7 /7: ModRM 01 111 001, disp8" },
	{ "imulb %cl", "F6 E9", "IMUL r/m8 = F6 /5: ModRM 11 101 001" },
	{ "imulw %cx", "66 F7 E9", "IMUL r/m16 = 66 F7 /5" },
	{ "imull (%rax)", "F7 28", "IMUL r/m32 = F7 /5: ModRM 00 101 000" },
	{ "imulq %r9", "49 F7 E9", "IMUL r/m64 = REX.W F7 /5; REX.B for r9" },
	{ "leaw 8(%rcx), %cx", "66 8D 49 08", "LEA r16,m = 66 8D /r: ModRM 01 001 001, disp8" },
	{ "nopw %cx", "66 0F 1F C1", "NOP r/m16 = 66 0F 1F /0" },
	{ "nopw 0(%rax,%rax,1)", "66 0F 1F 04 00", "ModRM 00 000 100, SIB 00 000 000" },
	{ "nopl (%rax)", "0F 1F 00", "NOP r/m32 = 0F 1F /0" },
	{ "nopq (%rax)", "48 0F 1F 00", "REX.W 0F 1F /0" },
	{ "cbtw", "66 98", "CBW = 66 98" },
	{ "cwtl", "98", "CWDE = 98" },
	{ "cltq", "48 98", "CDQE = REX.W 98" },
	{ "cwtd", "66 99", "CWD = 66 99" },
	{ "movsb %cl, %bx", "66 0F BE D9", "movsb with a 16-bit register is MOVSX r16,r/m8" },
	{ "movsb (%rcx), %ebx", "0F BE 19", "MOVSX r32,r/m8" },
	{ "movsb %cl, %rbx", "48 0F BE D9", "MOVSX r64,r/m8" },
	{ "movsw %cx, %ebx", "0F BF D9", "MOVSX r32,r/m16" },
	{ "movsw (%rcx), %rbx", "48 0F BF 19", "MOVSX r64,r/m16" },
	{ "movsl %ecx, %rbx", "48 63 D9", "MOVSXD r64,r/m32" },
	{ "movzb %sil, %bx", "66 40 0F B6 DE", "MOVZX r16,r/m8; sil needs a REX prefix, after 66" },
	{ "movzb (%rcx), %ebx", "0F B6 19", "MOVZX r32,r/m8" },
	{ "movzb %cl, %rbx", "48 0F B6 D9", "MOVZX r64,r/m8" },
	{ "movzw %cx, %ebx", "0F B7 D9", "MOVZX r32,r/m16" },
	{ "movzw (%rcx), %rbx", "48 0F B7 19", "MOVZX r64,r/m16" },
	{ "seteb %cl", "0F 94 C1", "SETE with the letter of its byte operand" },
	{ "setbb %cl", "0F 92 C1", "the condition b, then the letter b" },
	{ "setb %cl", "0F 92 C1", "the condition b alone" },
	{ "setnbb (%rcx)", "0F 93 01", "the condition nb, then the letter b" },
	{ "ltrw %ax", "0F 00 D8", "LTR takes a 16-bit operand" },
	{ "lgdtq (%rax)", "0F 01 10", "LGDT = 0F 01 /2" },
	{ "lidtq (%rax)", "0F 01 18", "LIDT = 0F 01 /3" },
	{ "fxsaveq (%rdi)", "48 0F AE 07", "FXSAVE64" },
	{ "fxrstorq (%rdi)", "48 0F AE 0F", "FXRSTOR64" },
	{ "xsaveq (%rdi)", "48 0F AE 27", "XSAVE64" },
	{ "xrstorq (%rdi)", "48 0F AE 2F", "XRSTOR64" },
	{ "xsaveoptq (%rdi)", "48 0F AE 37", "XSAVEOPT64" },
	{ "filds (%rax)", "DF 00", "FILD m16int = DF /0" },
	{ "fildll (%rax)", "DF 28", "FILD m64int = DF /5" },
	{ "fistps (%rax)", "DF 18", "FISTP m16int = DF /3" },
	{ "fistpll (%rax)", "DF 38", "FISTP m64int = DF /7" },
	{ "fldcww (%rax)", "D9 28", "FLDCW m2byte = D9 /5" },
	{ "fnstcww (%rax)", "D9 38", "FNSTCW m2byte = D9 /7" },
	{ "fnstsww (%rax)", "DD 38", "FNSTSW m2byte = DD /7" },
	{ "fadds (%rax)", "D8 00", "FADD m32fp = D8 /0" },
	{ "faddl (%rax)", "DC 00", "FADD m64fp = DC /0" },
	{ "fsubs (%rax)", "D8 20", "FSUB m32fp = D8 /4" },
	{ "fsubl (%rax)", "DC 20", "FSUB m64fp = DC /4" },
	{ "fmuls (%rax)", "D8 08", "FMUL m32fp = D8 /1" },
	{ "fmull (%rax)", "DC 08", "FMUL m64fp = DC /1" },
	{ "fdivs (%rax)", "D8 30", "FDIV m32fp = D8 /6" },
	{ "fdivl (%rax)", "DC 30", "FDIV m64fp = DC /6" }
};

/*
 * The string instructions with their operands written, the port register in parentheses included.
 *
 * The override of the source is written as a prefix whatever its segment is; in 64-bit code only %fs and %gs change what
 * is read ([SDM1] Vol.1 3.4.2.1 "Segment Registers in 64-Bit Mode").
 *
 * Values referenced: [SDM2] Vol.2 MOVS (A4, A5), CMPS (A6, A7), LODS (AC, AD), STOS (AA, AB), SCAS (AE, AF), INS (6C,
 * 6D), OUTS (6E, 6F), IN (EC, ED) and OUT (EE, EF) pages, and 2.1.1 Instruction Prefixes (26, 2E, 36, 64, 65: segment
 * override; 66: operand size; 67: address size; F2, F3: repeat).
 */
static const struct x64_vector string_vectors[] = {
	{ "movsb (%rsi), (%rdi)", "A4", "the operands of MOVS name what it always uses" },
	{ "movsb %ds:(%rsi), %es:(%rdi)", "A4", "%ds and %es are the segments it uses without a prefix" },
	{ "movsw (%rsi), (%rdi)", "66 A5", "66 = 16-bit" },
	{ "movsl 0(%rsi), %es:0(%rdi)", "A5", "a displacement of zero adds nothing" },
	{ "movsq (%rsi), (%rdi)", "48 A5", "REX.W = 64-bit" },
	{ "movsb %es:(%rsi), %es:(%rdi)", "26 A4", "26 = the override of %es, which the processor ignores" },
	{ "movsb %cs:(%rsi), (%rdi)", "2E A4", "2E = the override of %cs, which the processor ignores" },
	{ "movsb %ss:(%rsi), (%rdi)", "36 A4", "36 = the override of %ss, which the processor ignores" },
	{ "movsq %fs:(%rsi), %es:(%rdi)", "64 48 A5", "64 = the source from %fs" },
	{ "movsw %gs:(%rsi), %es:(%rdi)", "65 66 A5", "65 = the source from %gs" },
	{ "movsb (%esi), (%edi)", "67 A4", "67 = 32-bit addresses" },
	{ "movsq %gs:(%esi), %es:(%edi)", "65 67 48 A5", "the segment before the address size" },
	{ "rep movsb (%rsi), (%rdi)", "F3 A4", "the repeat prefix with the operands written" },
	{ "rep movsw %ds:(%rsi), %es:(%rdi)", "F3 66 A5", "the repeat prefix before the operand size" },
	{ "rep movsw %fs:(%esi), (%edi)", "F3 64 67 66 A5", "every prefix, in the fixed order" },
	{ "cmpsb %es:(%rdi), %ds:(%rsi)", "A6", "CMPS: the destination is written first" },
	{ "cmpsw (%rdi), %gs:(%rsi)", "65 66 A7", "CMPS with the source from %gs" },
	{ "cmpsl (%edi), (%esi)", "67 A7", "CMPS with 32-bit addresses" },
	{ "repe cmpsq %es:(%rdi), (%rsi)", "F3 48 A7", "REPE CMPS" },
	{ "lodsb (%rsi)", "AC", "LODS without its accumulator" },
	{ "lodsb %ds:(%rsi), %al", "AC", "LODS with both operands" },
	{ "lodsw %ss:(%rsi), %ax", "36 66 AD", "LODS with the override of %ss" },
	{ "lods %fs:(%esi), %rax", "64 67 48 AD", "the accumulator gives the size" },
	{ "lods (%rsi), %al", "AC", "an 8-bit accumulator" },
	{ "stosb (%rdi)", "AA", "STOS without its accumulator" },
	{ "stosl %eax, %es:(%rdi)", "AB", "STOS with both operands" },
	{ "stos %ax, (%rdi)", "66 AB", "a 16-bit accumulator" },
	{ "rep stosq %rax, %es:(%rdi)", "F3 48 AB", "REP STOS" },
	{ "rep stosb %al, (%edi)", "F3 67 AA", "REP STOS with a 32-bit address" },
	{ "scasw (%rdi)", "66 AF", "SCAS without its accumulator" },
	{ "scas %es:(%rdi), %eax", "AF", "a 32-bit accumulator" },
	{ "repne scasb %es:(%rdi), %al", "F2 AE", "REPNE SCAS" },
	{ "insb %dx, (%rdi)", "6C", "INS with both operands" },
	{ "insw (%dx), %es:(%rdi)", "66 6D", "the port may be in parentheses" },
	{ "rep insl %dx, %es:(%edi)", "F3 67 6D", "REP INS with a 32-bit address" },
	{ "outsb (%rsi), %dx", "6E", "OUTS with both operands" },
	{ "outsw %cs:(%rsi), (%dx)", "2E 66 6F", "OUTS with the override of %cs" },
	{ "rep outsl %gs:(%rsi), %dx", "F3 65 6F", "REP OUTS from %gs" },
	{ "inb (%dx), %al", "EC", "IN with the port in parentheses" },
	{ "outw %ax, (%dx)", "66 EF", "OUT with the port in parentheses" }
};

/*
 * The system instructions: the interrupt flag, halt, the store and load fences, the control registers, increment and
 * decrement, and the instructions of a kernel's entry and exit paths.
 *
 * Values referenced: [SDM2] Vol.2 CLI (FA), STI (FB), HLT (F4), SFENCE (0F AE F8), LFENCE (0F AE E8), MOV to and from
 * control registers (0F 20 /r and 0F 22 /r: reg is the control register, rm the general register; %cr8 sets REX.R),
 * INC (FE /0, FF /0), DEC (FE /1, FF /1), SWAPGS (0F 01 F8), IRET (REX.W CF), SYSRET (REX.W 0F 07), RET far (REX.W CB),
 * PUSHF (9C), POPF (9D), RDMSR (0F 32), WRMSR (0F 30), LGDT (0F 01 /2), LIDT (0F 01 /3), LTR (0F 00 /3), PUSH (6A ib,
 * 68 id, FF /6), the GS segment override (65, 2.1.1) and MOVDQU (F3 0F 6F /r, F3 0F 7F /r).
 */
static const struct x64_vector system_vectors[] = {
	{ "cli", "FA", "CLI = FA" },
	{ "sti", "FB", "STI = FB" },
	{ "hlt", "F4", "HLT = F4" },
	{ "sfence", "0F AE F8", "SFENCE = 0F AE F8" },
	{ "lfence", "0F AE E8", "LFENCE = 0F AE E8" },
	{ "movq %cr0, %rax", "0F 20 C0", "MOV r64,CR0 = 0F 20 /r; reg=0 (CR0) rm=rax(0): ModRM 11 000 000" },
	{ "movq %cr2, %rax", "0F 20 D0", "reg=2: ModRM 11 010 000" },
	{ "movq %cr3, %rax", "0F 20 D8", "reg=3: ModRM 11 011 000" },
	{ "movq %cr4, %rax", "0F 20 E0", "reg=4: ModRM 11 100 000" },
	{ "movq %cr4, %rdx", "0F 20 E2", "reg=4 rm=rdx(2): ModRM 11 100 010" },
	{ "movq %cr0, %r8", "41 0F 20 C0", "rm=r8 needs REX.B: 0100 0001, ModRM 11 000 000" },
	{ "movq %cr3, %r15", "41 0F 20 DF", "REX.B; reg=3 rm=r15 (111): ModRM 11 011 111" },
	{ "movq %cr8, %rax", "44 0F 20 C0", "MOV r64,CR8 = REX.R 0F 20 /0: REX 0100 0100, ModRM 11 000 000" },
	{ "movq %cr8, %r9", "45 0F 20 C1", "REX.R and REX.B: 0100 0101; rm=r9 (001): ModRM 11 000 001" },
	{ "movq %rax, %cr0", "0F 22 C0", "MOV CR0,r64 = 0F 22 /r; reg=0 rm=rax(0)" },
	{ "movq %rdx, %cr2", "0F 22 D2", "reg=2 rm=rdx(2): ModRM 11 010 010" },
	{ "movq %rcx, %cr3", "0F 22 D9", "reg=3 rm=rcx(1): ModRM 11 011 001" },
	{ "movq %rdi, %cr4", "0F 22 E7", "reg=4 rm=rdi(7): ModRM 11 100 111" },
	{ "movq %r8, %cr3", "41 0F 22 D8", "REX.B; reg=3 rm=r8 (000): ModRM 11 011 000" },
	{ "movq %rax, %cr8", "44 0F 22 C0", "MOV CR8,r64 = REX.R 0F 22 /0" },
	{ "movq %r10, %cr8", "45 0F 22 C2", "REX.R and REX.B; rm=r10 (010): ModRM 11 000 010" },
	{ "mov %cr0, %rax", "0F 20 C0", "mov without a suffix is the same MOV r64,CR0" },
	{ "mov %cr8, %r9", "45 0F 20 C1", "mov without a suffix: REX.R and REX.B" },
	{ "mov %rax, %cr3", "0F 22 D8", "mov without a suffix is the same MOV CR3,r64" },
	{ "mov %r10, %cr8", "45 0F 22 C2", "mov without a suffix: REX.R and REX.B" },
	{ "incb %al", "FE C0", "INC r/m8 = FE /0: ModRM 11 000 000" },
	{ "incb %cl", "FE C1", "rm=cl(1)" },
	{ "incb %sil", "40 FE C6", "sil needs the empty REX 40; rm=6: ModRM 11 000 110" },
	{ "incb %r9b", "41 FE C1", "REX.B; rm=r9b (001)" },
	{ "incb (%rax)", "FE 00", "ModRM 00 000 000" },
	{ "incb 8(%rax)", "FE 40 08", "ModRM 01 000 000, disp8 08" },
	{ "incw %ax", "66 FF C0", "INC r/m16 = 66 FF /0" },
	{ "incw %r10w", "66 41 FF C2", "66 then REX.B; rm=r10w (010): ModRM 11 000 010" },
	{ "incw (%rbx)", "66 FF 03", "ModRM 00 000 011" },
	{ "incl %eax", "FF C0", "INC r/m32 = FF /0" },
	{ "incl %r8d", "41 FF C0", "REX.B; rm=000" },
	{ "incl (%rdi)", "FF 07", "ModRM 00 000 111" },
	{ "incl 4(%rsp)", "FF 44 24 04", "ModRM 01 000 100, SIB 24, disp8 04" },
	{ "incq %rax", "48 FF C0", "INC r/m64 = REX.W FF /0" },
	{ "incq %rdx", "48 FF C2", "rm=rdx(2)" },
	{ "incq %r15", "49 FF C7", "REX.W+B; rm=r15 (111)" },
	{ "incq (%rax)", "48 FF 00", "ModRM 00 000 000" },
	{ "incq 16(%r12)", "49 FF 44 24 10", "REX.W+B; base r12 needs a SIB: ModRM 01 000 100, SIB 24, disp8 10" },
	{ "decb %al", "FE C8", "DEC r/m8 = FE /1: ModRM 11 001 000" },
	{ "decb %dil", "40 FE CF", "dil needs the empty REX 40; rm=7: ModRM 11 001 111" },
	{ "decb (%rax)", "FE 08", "ModRM 00 001 000" },
	{ "decw %ax", "66 FF C8", "DEC r/m16 = 66 FF /1" },
	{ "decw (%rbx)", "66 FF 0B", "ModRM 00 001 011" },
	{ "decl %ecx", "FF C9", "DEC r/m32 = FF /1: ModRM 11 001 001" },
	{ "decl %r9d", "41 FF C9", "REX.B; rm=001" },
	{ "decl (%rdi)", "FF 0F", "ModRM 00 001 111" },
	{ "decq %rax", "48 FF C8", "DEC r/m64 = REX.W FF /1" },
	{ "decq %rbx", "48 FF CB", "rm=rbx(3): ModRM 11 001 011" },
	{ "decq %r15", "49 FF CF", "REX.W+B; rm=111" },
	{ "decq (%rax)", "48 FF 08", "ModRM 00 001 000" },
	{ "decq 8(%rbp)", "48 FF 4D 08", "ModRM 01 001 101, disp8 08" },
	{ "lock incl (%rdi)", "F0 FF 07", "LOCK is allowed on INC with a memory destination" },
	{ "lock incw (%rdi)", "66 F0 FF 07", "66, then LOCK" },
	{ "lock decq (%rdi)", "F0 48 FF 0F", "F0 REX.W FF /1" },
	{ "lock decb (%rdi)", "F0 FE 0F", "F0 FE /1" },
	{ "cli\nsti\nhlt", "FA FB F4", "three one-byte instructions in a row" },
	{ "swapgs", "0F 01 F8", "SWAPGS = 0F 01 F8" },
	{ "iretq", "48 CF", "IRETQ = REX.W CF" },
	{ "sysretq", "48 0F 07", "SYSRET to 64-bit code = REX.W 0F 07" },
	{ "lretq", "48 CB", "far RET with a 64-bit operand = REX.W CB" },
	{ "pushfq", "9C", "PUSHFQ = 9C" },
	{ "popfq", "9D", "POPFQ = 9D" },
	{ "rdmsr", "0F 32", "RDMSR = 0F 32" },
	{ "wrmsr", "0F 30", "WRMSR = 0F 30" },
	{ "lgdt (%rdi)", "0F 01 17", "LGDT m = 0F 01 /2: ModRM 00 010 111" },
	{ "lidt 8(%rax)", "0F 01 58 08", "LIDT m = 0F 01 /3: ModRM 01 011 000, disp8" },
	{ "ltr %ax", "0F 00 D8", "LTR r/m16 = 0F 00 /3 with no operand-size prefix: ModRM 11 011 000" },
	{ "ltr %r9w", "41 0F 00 D9", "REX.B; rm=r9w (001)" },
	{ "pushq $0", "6A 00", "PUSH imm8 = 6A ib" },
	{ "pushq $-128", "6A 80", "the lowest imm8" },
	{ "pushq $128", "68 80 00 00 00", "PUSH imm32 = 68 id once the value leaves the imm8" },
	{ "pushq $-0x80000000", "68 00 00 00 80", "the lowest sign-extended imm32" },
	{ "pushq 8(%r12)", "41 FF 74 24 08", "PUSH r/m64 = FF /6: REX.B, ModRM 01 110 100, SIB 24, disp8" },
	{ "pushq %gs:16", "65 FF 34 25 10 00 00 00", "GS override 65, then FF /6 with an absolute disp32" },
	{ "movq %gs:8, %rsp", "65 48 8B 24 25 08 00 00 00", "65 before REX.W; mod 00 rm 100, SIB 00 100 101" },
	{ "movl %ecx, %gs:4(%r13,%r14,8)", "65 43 89 4C F5 04", "65, REX.X+B; ModRM 01 001 100, SIB 11 110 101, disp8" },
	{ "movdqu (%rdi), %xmm0", "F3 0F 6F 07", "MOVDQU xmm, xmm/m128 = F3 0F 6F /r" },
	{ "movdqu %xmm15, 16(%r8)", "F3 45 0F 7F 78 10", "MOVDQU xmm/m128, xmm = F3 0F 7F /r; F3 before REX.R+B" },
	{ "vmovdqu (%rdi), %ymm0", "C5 FE 6F 07", "VMOVDQU ymm, ymm/m256 = VEX.256.F3.0F 6F /r; two-byte VEX: R=1 vvvv=1111 L=1 pp=10 -> FE" },
	{ "vmovdqu %ymm0, (%rdi)", "C5 FE 7F 07", "VMOVDQU ymm/m256, ymm = VEX.256.F3.0F 7F /r" },
	{ "vmovdqu (%r8), %ymm9", "C4 41 7E 6F 08", "REX.R+B: three-byte VEX, ~R=0 ~X=1 ~B=0 map 00001 -> 41; W=0 vvvv=1111 L=1 pp=10 -> 7E" },
	{ "vmovdqu %xmm1, (%rdi)", "C5 FA 7F 0F", "VMOVDQU xmm/m128, xmm = VEX.128.F3.0F 7F /r; L=0 -> FA" },
	{ "vmovdqu 32(%rdi,%r9,4), %ymm3", "C4 A1 7E 6F 5C 8F 20", "REX.X: ~R=1 ~X=0 ~B=1 -> A1; ModRM 01 011 100, SIB 10 001 111, disp8" },
	{ "vmovdqu %ymm12, 64(%r13)", "C4 41 7E 7F 65 40", "REX.R+B: ~R=0 ~X=1 ~B=0 -> 41; ModRM 01 100 101, disp8" },
	{ "vmovdqu %gs:8(%rax), %ymm0", "65 C5 FE 6F 40 08", "the segment override 65 comes before the VEX prefix" },
	{ "movw %ax, %ds", "8E D8", "MOV Sreg, r/m16 = 8E /r without 66: reg=3 (ds) rm=ax: ModRM 11 011 000" },
	{ "movw %ax, %es", "8E C0", "reg=0 (es): ModRM 11 000 000" },
	{ "movw %ax, %ss", "8E D0", "reg=2 (ss): ModRM 11 010 000" },
	{ "movl %eax, %ds", "8E D8", "the 32-bit register names the same load" },
	{ "movq %rax, %ss", "48 8E D0", "REX.W + 8E /r" },
	{ "movw (%rax), %gs", "8E 28", "a load from memory: reg=5 (gs), ModRM 00 101 000" },
	{ "movw %ds, %ax", "66 8C D8", "MOV r16, Sreg = 66 8C /r: reg=3 rm=ax" },
	{ "movl %ds, %eax", "8C D8", "MOV r32, Sreg = 8C /r" },
	{ "movq %ds, %rax", "48 8C D8", "MOV r64, Sreg = REX.W + 8C /r" },
	{ "movq %fs, %rax", "48 8C E0", "%fs without ':' is the register: reg=4" },
	{ "movl %gs, %r9d", "41 8C E9", "reg=5 (gs), REX.B for r9d: ModRM 11 101 001" },
	{ "movw %fs, (%rax)", "8C 20", "a store to memory is 16 bits wide without 66: ModRM 00 100 000" },
	{ "movw %cs, %ax", "66 8C C8", "%cs may be stored: reg=1" },
	{ "wbinvd", "0F 09", "WBINVD = 0F 09" },
	{ "fninit", "DB E3", "FNINIT = DB E3, without the FWAIT of FINIT" },
	{ "fnstsw %ax", "DF E0", "FNSTSW AX = DF E0" },
	{ "fnstsw -2(%rbp)", "DD 7D FE", "FNSTSW m2byte = DD /7: ModRM 01 111 101, disp8" },
	{ "fxsave (%rdi)", "0F AE 07", "FXSAVE m512byte = 0F AE /0" },
	{ "fxrstor 16(%rax)", "0F AE 48 10", "FXRSTOR = 0F AE /1: ModRM 01 001 000, disp8" },
	{ "fxsave64 (%rdi)", "48 0F AE 07", "FXSAVE64 = REX.W 0F AE /0" },
	{ "fxrstor64 (%r8)", "49 0F AE 08", "FXRSTOR64 = REX.W 0F AE /1, REX.B for r8" },
	{ "xsave (%rdi)", "0F AE 27", "XSAVE = 0F AE /4" },
	{ "xrstor (%rdi)", "0F AE 2F", "XRSTOR = 0F AE /5" },
	{ "xsaveopt (%rdi)", "0F AE 37", "XSAVEOPT = 0F AE /6" },
	{ "xsave64 (%rdi)", "48 0F AE 27", "XSAVE64 = REX.W 0F AE /4" },
	{ "xrstor64 64(%rsp)", "48 0F AE 6C 24 40", "XRSTOR64 = REX.W 0F AE /5: ModRM 01 101 100, SIB 24, disp8" },
	{ "xsaveopt64 (%r12)", "49 0F AE 34 24", "XSAVEOPT64 = REX.W 0F AE /6: REX.B, SIB for r12" },
	{ "xsetbv", "0F 01 D1", "XSETBV = 0F 01 D1" },
	{ "rdrand %ax", "66 0F C7 F0", "RDRAND r16 = 66 0F C7 /6: ModRM 11 110 000" },
	{ "rdrand %edx", "0F C7 F2", "RDRAND r32 = 0F C7 /6" },
	{ "rdrand %rdx", "48 0F C7 F2", "RDRAND r64 = REX.W 0F C7 /6" },
	{ "rdrand %r9", "49 0F C7 F1", "REX.W+B; rm=r9 (001)" },
	{ "rdrandq %rax", "48 0F C7 F0", "the size letter names the same instruction" },
	{ "rdrandl %r10d", "41 0F C7 F2", "REX.B; rm=r10d (010)" },
	{ "rdrandw %cx", "66 0F C7 F1", "66; rm=cx (001)" },
	{ "inb $0x60, %al", "E4 60", "IN AL, imm8 = E4 ib" },
	{ "inb %dx, %al", "EC", "IN AL, DX = EC" },
	{ "inw $0x60, %ax", "66 E5 60", "IN AX, imm8 = 66 E5 ib" },
	{ "inw %dx, %ax", "66 ED", "IN AX, DX = 66 ED" },
	{ "inl $0xcf, %eax", "E5 CF", "IN EAX, imm8 = E5 ib" },
	{ "inl %dx, %eax", "ED", "IN EAX, DX = ED" },
	{ "outb %al, $0x80", "E6 80", "OUT imm8, AL = E6 ib" },
	{ "outb %al, %dx", "EE", "OUT DX, AL = EE" },
	{ "outw %ax, $0xff", "66 E7 FF", "OUT imm8, AX = 66 E7 ib" },
	{ "outw %ax, %dx", "66 EF", "OUT DX, AX = 66 EF" },
	{ "outl %eax, $0", "E7 00", "OUT imm8, EAX = E7 ib" },
	{ "outl %eax, %dx", "EF", "OUT DX, EAX = EF" },
	{ "rep insw", "F3 66 6D", "REP, then 66, then INSW = 6D" },
	{ "rep outsw", "F3 66 6F", "REP, then 66, then OUTSW = 6F" },
	{ "insb", "6C", "INSB = 6C" },
	{ "insw", "66 6D", "INSW = 66 6D" },
	{ "insl", "6D", "INSD = 6D" },
	{ "outsb", "6E", "OUTSB = 6E" },
	{ "outsw", "66 6F", "OUTSW = 66 6F" },
	{ "outsl", "6F", "OUTSD = 6F" },
	{ "invlpg (%rax)", "0F 01 38", "INVLPG m = 0F 01 /7: ModRM 00 111 000" },
	{ "invlpg 8(%r13)", "41 0F 01 7D 08", "REX.B; ModRM 01 111 101, disp8" },
	{ "clflush (%rdi)", "0F AE 3F", "CLFLUSH m8 = 0F AE /7" },
	{ "clflush 64(%r9,%rcx,8)", "41 0F AE 7C C9 40", "REX.B; ModRM 01 111 100, SIB 11 001 001, disp8" },
	{ "monitor", "0F 01 C8", "MONITOR = 0F 01 C8" },
	{ "mwait", "0F 01 C9", "MWAIT = 0F 01 C9" },
	{ "movq %dr6, %rax", "0F 21 F0", "MOV r64, DR6 = 0F 21 /r: reg=6 rm=rax" },
	{ "movq %dr7, %r9", "41 0F 21 F9", "REX.B; reg=7 rm=r9 (001)" },
	{ "movq %rax, %dr0", "0F 23 C0", "MOV DR0, r64 = 0F 23 /r" },
	{ "movq %r12, %dr7", "41 0F 23 FC", "REX.B; reg=7 rm=r12 (100)" },
	{ "mov %dr3, %rdx", "0F 21 DA", "mov without a suffix is the same MOV r64, DR3" },
	{ "mov %rcx, %dr2", "0F 23 D1", "mov without a suffix is the same MOV DR2, r64" }
};

/*
 * The arithmetic with a carry and the multiplications the ALU table leaves out.
 *
 * Values referenced: [SDM2] Vol.2 ADC (10 to 15, 80 /2, 81 /2, 83 /2), SBB (18 to 1D, 80 /3, 81 /3, 83 /3), MUL (F6 /4,
 * F7 /4) and IMUL (6B /r ib, 69 /r id) pages.
 */
static const struct x64_vector carry_vectors[] = {
	{ "adcb $5, %al", "14 05", "ADC AL, imm8 = 14 ib" },
	{ "adcb $-1, %cl", "80 D1 FF", "ADC r/m8, imm8 = 80 /2 ib" },
	{ "adcw $1000, %ax", "66 15 E8 03", "66, ADC AX, imm16 = 15 iw" },
	{ "adcw $0xffff, %cx", "66 83 D1 FF", "66, 83 /2 ib: 0xffff is -1 in 16 bits" },
	{ "adcl $0xffffff80, %eax", "83 D0 80", "83 /2 ib: the same value as -128 in 32 bits" },
	{ "adcl $1000, %eax", "15 E8 03 00 00", "ADC EAX, imm32 = 15 id" },
	{ "adcl $1000, %ecx", "81 D1 E8 03 00 00", "81 /2 id" },
	{ "adcq $0, %rdx", "48 83 D2 00", "REX.W, 83 /2 ib" },
	{ "adcq $1000, %rax", "48 15 E8 03 00 00", "REX.W, 15 id" },
	{ "adcq %rcx, %rdx", "48 11 CA", "ADC r/m64, r64 = 11 /r: reg = rcx" },
	{ "adcq 8(%rsi), %r8", "4C 13 46 08", "ADC r64, r/m64 = 13 /r" },
	{ "adcb (%rax), %sil", "40 12 30", "12 /r; sil needs a REX prefix" },
	{ "adcw %r9w, (%rax)", "66 44 11 08", "66, REX.R, 11 /r" },
	{ "sbbb $5, %al", "1C 05", "SBB AL, imm8 = 1C ib" },
	{ "sbbl %eax, %eax", "19 C0", "SBB r/m32, r32 = 19 /r" },
	{ "sbbq $0, %rdx", "48 83 DA 00", "REX.W, 83 /3 ib" },
	{ "sbbl $1000, %eax", "1D E8 03 00 00", "SBB EAX, imm32 = 1D id" },
	{ "sbbl $1000, %edx", "81 DA E8 03 00 00", "81 /3 id" },
	{ "sbbq (%rsi), %rax", "48 1B 06", "REX.W, 1B /r" },
	{ "sbbq %rax, (%rdi)", "48 19 07", "REX.W, 19 /r" },
	{ "sbbw %cx, %dx", "66 19 CA", "66, 19 /r" },
	{ "sbbb %cl, (%rax)", "18 08", "18 /r" },
	{ "mulb %cl", "F6 E1", "MUL r/m8 = F6 /4" },
	{ "mulw (%rax)", "66 F7 20", "66, F7 /4" },
	{ "mull %ecx", "F7 E1", "F7 /4" },
	{ "mulq 8(%rsi)", "48 F7 66 08", "REX.W, F7 /4" },
	{ "imulq $5, %rcx", "48 6B C9 05", "IMUL r64, r/m64, imm8 = 6B /r ib with the register in both fields" },
	{ "imull $1000, %r8d", "45 69 C0 E8 03 00 00", "69 /r id, REX.R and REX.B" },
	{ "imulw $-2, %cx", "66 6B C9 FE", "66, 6B /r ib" },
	{ "imulw $1000, %cx", "66 69 C9 E8 03", "66, 69 /r iw" },
	{ "imull $0xfffffffe, %ecx", "6B C9 FE", "6B /r ib: -2 in 32 bits" },
	{ "imulq $-1000, %rcx", "48 69 C9 18 FC FF FF", "REX.W, 69 /r id" }
};

/*
 * The rotates, the shifts written with one operand or as sal, and the double shifts.
 *
 * Values referenced: [SDM2] Vol.2 RCL/RCR/ROL/ROR and SAL/SAR/SHL/SHR (D0 /n and D1 /n by one, C0 /n ib, C1 /n ib, D2 /n
 * and D3 /n by CL), SHLD (0F A4, 0F A5) and SHRD (0F AC, 0F AD) pages.
 */
static const struct x64_vector rotate_vectors[] = {
	{ "rolb $1, %al", "D0 C0", "D0 /0: a rotate by one has its own opcode" },
	{ "rolw $8, %cx", "66 C1 C1 08", "66, C1 /0 ib" },
	{ "roll %cl, %edx", "D3 C2", "D3 /0" },
	{ "rolq %r8", "49 D1 C0", "D1 /0, one operand is by one" },
	{ "rolb $3, (%rax)", "C0 00 03", "C0 /0 ib" },
	{ "rorl $7, %eax", "C1 C8 07", "C1 /1 ib" },
	{ "rorq $1, (%rax)", "48 D1 08", "REX.W, D1 /1" },
	{ "rorb %cl, %sil", "40 D2 CE", "REX, D2 /1" },
	{ "rorw $1, %ax", "66 D1 C8", "66, D1 /1" },
	{ "rclw $3, %ax", "66 C1 D0 03", "66, C1 /2 ib" },
	{ "rcll %cl, (%rax)", "D3 10", "D3 /2" },
	{ "rcrb $1, %al", "D0 D8", "D0 /3" },
	{ "rcrw %cl, %ax", "66 D3 D8", "66, D3 /3" },
	{ "rclq $1, %rdx", "48 D1 D2", "REX.W, D1 /2" },
	{ "rclb %cl, %al", "D2 D0", "D2 /2" },
	{ "rcrq %rax", "48 D1 D8", "REX.W, D1 /3" },
	{ "rcrl $5, %ecx", "C1 D9 05", "C1 /3 ib" },
	{ "shlq %rcx", "48 D1 E1", "REX.W, D1 /4, one operand is by one" },
	{ "shrb (%rax)", "D0 28", "D0 /5" },
	{ "sarl %edx", "D1 FA", "D1 /7" },
	{ "salq $1, %rax", "48 D1 E0", "SAL is SHL, and by one is D1 /4" },
	{ "sall $5, %eax", "C1 E0 05", "C1 /4 ib" },
	{ "salb %cl, %al", "D2 E0", "D2 /4" },
	{ "shldq $5, %rax, %rdx", "48 0F A4 C2 05", "SHLD r/m64, r64, imm8 = 0F A4 /r ib: reg = rax" },
	{ "shldl %cl, %eax, (%rdx)", "0F A5 02", "0F A5 /r" },
	{ "shldw %ax, %dx", "66 0F A5 C2", "66, 0F A5 /r: the count that is not written is %cl" },
	{ "shrdq $5, %r8, %rdx", "4C 0F AC C2 05", "REX.W and REX.R, 0F AC /r ib" },
	{ "shrdl %cl, %eax, %edx", "0F AD C2", "0F AD /r" },
	{ "shrdw $5, %ax, %dx", "66 0F AC C2 05", "66, 0F AC /r ib" },
	{ "shrdq %rax, %rdx", "48 0F AD C2", "REX.W, 0F AD /r" },
	{ "shlb %cl", "D0 E1", "D0 /4, by one" },
	{ "shlw %cx", "66 D1 E1", "66, D1 /4, by one" },
	{ "shll %ecx", "D1 E1", "D1 /4, by one" },
	{ "shrw %cx", "66 D1 E9", "66, D1 /5, by one" },
	{ "shrl %ecx", "D1 E9", "D1 /5, by one" },
	{ "shrq %rcx", "48 D1 E9", "REX.W, D1 /5, by one" },
	{ "sarb %cl", "D0 F9", "D0 /7, by one" },
	{ "sarw %cx", "66 D1 F9", "66, D1 /7, by one" },
	{ "sarq %rcx", "48 D1 F9", "REX.W, D1 /7, by one" },
	{ "rolb %cl", "D0 C1", "D0 /0, by one" },
	{ "rolw %cx", "66 D1 C1", "66, D1 /0, by one" },
	{ "roll %ecx", "D1 C1", "D1 /0, by one" },
	{ "rorb %cl", "D0 C9", "D0 /1, by one" },
	{ "rorw %cx", "66 D1 C9", "66, D1 /1, by one" },
	{ "rorl %ecx", "D1 C9", "D1 /1, by one" },
	{ "rorq %rcx", "48 D1 C9", "REX.W, D1 /1, by one" },
	{ "rclb %cl", "D0 D1", "D0 /2, by one" },
	{ "rclw %cx", "66 D1 D1", "66, D1 /2, by one" },
	{ "rcll %ecx", "D1 D1", "D1 /2, by one" },
	{ "rclq %rcx", "48 D1 D1", "REX.W, D1 /2, by one" },
	{ "rcrb %cl", "D0 D9", "D0 /3, by one" },
	{ "rcrw %cx", "66 D1 D9", "66, D1 /3, by one" },
	{ "rcrl %ecx", "D1 D9", "D1 /3, by one" },
	{ "shldl %eax, %edx", "0F A5 C2", "0F A5 /r, by %cl" },
	{ "shldq %rax, %rdx", "48 0F A5 C2", "REX.W, 0F A5 /r" },
	{ "shrdw %ax, %dx", "66 0F AD C2", "66, 0F AD /r" },
	{ "shrdl %eax, %edx", "0F AD C2", "0F AD /r" }
};

/*
 * The bit instructions, the byte swap and the conditional moves.
 *
 * Values referenced: [SDM2] Vol.2 BT, BTS, BTR and BTC (0F BA /4 to /7 ib, 0F A3, AB, B3, BB), BSF and BSR (0F BC, 0F BD),
 * BSWAP (0F C8+rd) and CMOVcc (0F 40+cc /r) pages.
 */
static const struct x64_vector bit_vectors[] = {
	{ "btl $5, %eax", "0F BA E0 05", "BT r/m32, imm8 = 0F BA /4 ib" },
	{ "btq %rax, (%rdx)", "48 0F A3 02", "REX.W, 0F A3 /r" },
	{ "btw $3, (%rax)", "66 0F BA 20 03", "66, 0F BA /4 ib" },
	{ "btsl %eax, (%rdx)", "0F AB 02", "0F AB /r" },
	{ "btsw $5, %ax", "66 0F BA E8 05", "66, 0F BA /5 ib" },
	{ "btrw %ax, %dx", "66 0F B3 C2", "66, 0F B3 /r" },
	{ "btcq %rax, %rdx", "48 0F BB C2", "REX.W, 0F BB /r" },
	{ "bsfw %ax, %dx", "66 0F BC D0", "66, 0F BC /r" },
	{ "bsrl (%rax), %edx", "0F BD 10", "0F BD /r" },
	{ "btsq $63, %rax", "48 0F BA E8 3F", "REX.W, 0F BA /5 ib" },
	{ "btrl $1, (%rax)", "0F BA 30 01", "0F BA /6 ib" },
	{ "btrq %r8, %rax", "4C 0F B3 C0", "REX.W and REX.R, 0F B3 /r" },
	{ "btcl $1, %ecx", "0F BA F9 01", "0F BA /7 ib" },
	{ "btcw %ax, (%rdx)", "66 0F BB 02", "66, 0F BB /r" },
	{ "bt $5, (%rax)", "0F BA 20 05", "a bit of memory by number: 32 bits without a letter" },
	{ "bsfl %eax, %edx", "0F BC D0", "0F BC /r: reg = edx" },
	{ "bsfq (%rax), %rdx", "48 0F BC 10", "REX.W, 0F BC /r" },
	{ "bsrw %ax, %dx", "66 0F BD D0", "66, 0F BD /r" },
	{ "bsrq %r9, %rax", "49 0F BD C1", "REX.W and REX.B, 0F BD /r" },
	{ "bswapl %eax", "0F C8", "0F C8+rd" },
	{ "bswapq %r9", "49 0F C9", "REX.W and REX.B, 0F C8+rd" },
	{ "cmovel %eax, %edx", "0F 44 D0", "CMOVE r32, r/m32 = 0F 44 /r" },
	{ "cmovll %eax, %edx", "0F 4C D0", "the condition l and then the letter l: 0F 4C /r" },
	{ "cmovl %eax, %edx", "0F 4C D0", "the whole rest is the condition l" },
	{ "cmovneq (%rax), %r8", "4C 0F 45 00", "REX.W and REX.R, 0F 45 /r" },
	{ "cmovaw %ax, %dx", "66 0F 47 D0", "66, 0F 47 /r" },
	{ "cmovnbe %rax, %rdx", "48 0F 47 D0", "nbe is a: REX.W from the registers" },
	{ "cmovs %eax, %edx", "0F 48 D0", "the condition s, 0F 48 /r" }
};

/*
 * The branches on a count, the far branches, and the system and port instructions of hand-written assembly.
 *
 * Values referenced: [SDM2] Vol.2 LOOP/LOOPcc, Jcc, CALL, JMP, ENTER, INT n, RET, CLC, STC, CMC, CBW/CWDE/CDQE, CWD/CDQ/CQO,
 * SGDT, SIDT, SLDT, LLDT, STR, LMSW, SMSW, CLTS, SYSENTER, SYSEXIT, XRSTORS, XSAVEC, XSAVES, IN and OUT pages.
 */
static const struct x64_vector control_vectors[] = {
	{ "1: loop 1b", "E2 FE", "E2 cb: the displacement -2 counts from the next instruction" },
	{ "1: loope 1b", "E1 FE", "E1 cb" },
	{ "1: loopz 1b", "E1 FE", "LOOPZ is LOOPE" },
	{ "1: loopne 1b", "E0 FE", "E0 cb" },
	{ "1: loopnz 1b", "E0 FE", "LOOPNZ is LOOPNE" },
	{ "jrcxz 1f\n1: nop", "E3 00 90", "E3 cb with displacement 0, then the NOP" },
	{ ".att_syntax\n.att_syntax prefix\nnop", "90", "the AT&T syntax is the only one: the directive writes nothing" },
	{ "jecxz 1f\n1: nop", "67 E3 00 90", "67 = the count is ECX" },
	{ "lcall *(%rax)", "FF 18", "CALL m16:32 = FF /3" },
	{ "lcallw *(%rax)", "66 FF 18", "66 = m16:16" },
	{ "lcallq *8(%rsp)", "48 FF 5C 24 08", "REX.W = m16:64" },
	{ "ljmp *(%rax)", "FF 28", "JMP m16:32 = FF /5" },
	{ "ljmpl *8(%rax)", "FF 68 08", "FF /5" },
	{ "ljmpw *(%rax)", "66 FF 28", "66 = m16:16" },
	{ "lcalll *(%rax)", "FF 18", "FF /3" },
	{ "ljmpq *(%r8)", "49 FF 28", "REX.W and REX.B" },
	{ "enter $16, $0", "C8 10 00 00", "C8 iw ib: the size of the frame first" },
	{ "enter $0x1234, $31", "C8 34 12 1F", "C8 iw ib" },
	{ "int3", "CC", "CC" },
	{ "rep ret", "F3 C3", "F3 before RET" },
	{ "repz retq", "F3 C3", "F3 before RET" },
	{ "rep ret $8", "F3 C2 08 00", "F3, C2 iw" },
	{ "rep retw", "F3 66 C3", "F3, 66, C3" },
	{ "clc", "F8", "F8" },
	{ "stc", "F9", "F9" },
	{ "cmc", "F5", "F5" },
	{ "cbw", "66 98", "CBW, the name of the manual" },
	{ "cwde", "98", "CWDE = 98" },
	{ "cdqe", "48 98", "CDQE = REX.W 98" },
	{ "cwd", "66 99", "CWD = 66 99" },
	{ "cdq", "99", "CDQ = 99" },
	{ "cqo", "48 99", "CQO = REX.W 99" },
	{ "sgdt (%rax)", "0F 01 00", "0F 01 /0" },
	{ "sidt 8(%rsp)", "0F 01 4C 24 08", "0F 01 /1" },
	{ "sgdtq (%rax)", "0F 01 00", "the 64-bit form is the only one" },
	{ "sidtq (%rax)", "0F 01 08", "0F 01 /1" },
	{ "lldt %ax", "0F 00 D0", "0F 00 /2" },
	{ "lldtw (%rax)", "0F 00 10", "0F 00 /2" },
	{ "lmsw %ax", "0F 01 F0", "0F 01 /6" },
	{ "lmsww (%rax)", "0F 01 30", "0F 01 /6" },
	{ "sldt %ax", "66 0F 00 C0", "66, 0F 00 /0" },
	{ "sldt (%rax)", "0F 00 00", "a store to memory takes no 66" },
	{ "sldtw (%rax)", "0F 00 00", "0F 00 /0" },
	{ "sldtl %eax", "0F 00 C0", "0F 00 /0" },
	{ "sldtq %rax", "48 0F 00 C0", "REX.W, 0F 00 /0" },
	{ "strw %ax", "66 0F 00 C8", "66, 0F 00 /1" },
	{ "str (%rax)", "0F 00 08", "0F 00 /1" },
	{ "strl %eax", "0F 00 C8", "0F 00 /1" },
	{ "strq %rax", "48 0F 00 C8", "REX.W, 0F 00 /1" },
	{ "smsw %eax", "0F 01 E0", "0F 01 /4" },
	{ "smswl %eax", "0F 01 E0", "0F 01 /4" },
	{ "smsww (%rax)", "0F 01 20", "0F 01 /4" },
	{ "smsww %ax", "66 0F 01 E0", "66, 0F 01 /4: a register of 16 bits takes the prefix" },
	{ "smswq %r8", "49 0F 01 E0", "REX.W and REX.B, 0F 01 /4" },
	{ "clts", "0F 06", "0F 06" },
	{ "sysenter", "0F 34", "0F 34" },
	{ "sysexit", "0F 35", "0F 35" },
	{ "sysexitl", "0F 35", "0F 35" },
	{ "sysexitq", "48 0F 35", "REX.W, 0F 35" },
	{ "xrstors (%rax)", "0F C7 18", "0F C7 /3" },
	{ "xrstors64 (%rax)", "48 0F C7 18", "REX.W, 0F C7 /3" },
	{ "xsavec (%rax)", "0F C7 20", "0F C7 /4" },
	{ "xsavec64 (%rax)", "48 0F C7 20", "REX.W, 0F C7 /4" },
	{ "xsaves (%rax)", "0F C7 28", "0F C7 /5" },
	{ "xsaves64 (%rax)", "48 0F C7 28", "REX.W, 0F C7 /5" },
	{ "inb $5", "E4 05", "IN AL, imm8 = E4 ib, the accumulator left out" },
	{ "inw %dx", "66 ED", "66 ED" },
	{ "inl (%dx)", "ED", "ED" },
	{ "outb $5", "E6 05", "E6 ib" },
	{ "outw %dx", "66 EF", "66 EF" },
	{ "outl %dx", "EF", "EF" },
	{ "inb %dx", "EC", "EC" },
	{ "inw $200", "66 E5 C8", "66, E5 ib" },
	{ "inl $200", "E5 C8", "E5 ib" },
	{ "outb %dx", "EE", "EE" },
	{ "outw $200", "66 E7 C8", "66, E7 ib" },
	{ "outl $200", "E7 C8", "E7 ib" }
};

/*
 * The forms of the data transfers that take memory first, a segment register or a wide immediate.
 *
 * Values referenced: [SDM2] Vol.2 PUSH, POP (0F A0, 0F A1, 0F A8, 0F A9, 8F /0, 6A ib, 68 iw), TEST, XCHG, MOVQ (F3 0F 7E),
 * MOV (REX.W B8+rd io) and CMPXCHG8B/CMPXCHG16B pages.
 */
static const struct x64_vector transfer_vectors[] = {
	{ "popq (%rax)", "8F 00", "POP r/m64 = 8F /0" },
	{ "popq 8(%r12)", "41 8F 44 24 08", "REX.B, 8F /0" },
	{ "pushq %fs", "0F A0", "0F A0" },
	{ "popq %fs", "0F A1", "0F A1" },
	{ "pushq %gs", "0F A8", "0F A8" },
	{ "popq %gs", "0F A9", "0F A9" },
	{ "pushw %fs", "66 0F A0", "66 0F A0" },
	{ "popw %gs", "66 0F A9", "66 0F A9" },
	{ "popw %fs", "66 0F A1", "66 0F A1" },
	{ "pushw %gs", "66 0F A8", "66 0F A8" },
	{ "pushw $0xffff", "66 6A FF", "66 6A ib: 0xffff is -1 in 16 bits" },
	{ "pushw $0xff80", "66 6A 80", "66 6A ib: 0xff80 is -128 in 16 bits" },
	{ "pushw $0xff7f", "66 68 7F FF", "66 68 iw: below -128" },
	{ "testq (%rax), %rcx", "48 85 08", "TEST takes its memory first too: 85 /r" },
	{ "testb (%rax), %cl", "84 08", "84 /r" },
	{ "testw (%rax), %cx", "66 85 08", "66, 85 /r" },
	{ "testl (%rax), %ecx", "85 08", "85 /r" },
	{ "xchgq (%rax), %rcx", "48 87 08", "REX.W, 87 /r" },
	{ "xchgb (%rax), %cl", "86 08", "86 /r" },
	{ "xchgw (%rax), %cx", "66 87 08", "66, 87 /r" },
	{ "movq %xmm1, %xmm9", "F3 44 0F 7E C9", "F3, REX.R, 0F 7E /r" },
	{ "movq $0x80000000, %rax", "48 B8 00 00 00 80 00 00 00 00", "REX.W, B8+rd io: more than a sign-extended 32-bit field holds" },
	{ "movq $0x123456789abcdef0, %r9", "49 B9 F0 DE BC 9A 78 56 34 12", "REX.W and REX.B, B8+rd io" },
	{ "cmpxchg8b (%rax)", "0F C7 08", "0F C7 /1" },
	{ "cmpxchg16b (%rsi)", "48 0F C7 0E", "REX.W, 0F C7 /1" }
};

/*
 * The mnemonics without a size letter: a register gives the size, and the encoding is the shortest.
 *
 * Values referenced: the pages of the instructions with their letters, and the accumulator forms of ADD, OR, AND, SUB, XOR,
 * CMP and TEST (04 ib, 05 id, 0D, 25, 2D, 34, 3D, A8, A9) and XCHG (90+rd).
 */
static const struct x64_vector bare_vectors[] = {
	{ "mov %rax, %rdx", "48 89 C2", "the registers give the size: REX.W, 89 /r" },
	{ "mov %al, (%rdx)", "88 02", "88 /r" },
	{ "mov (%rdx), %ax", "66 8B 02", "66, 8B /r" },
	{ "mov $1, %eax", "B8 01 00 00 00", "B8+rd id" },
	{ "mov $1, %rax", "48 C7 C0 01 00 00 00", "REX.W, C7 /0 id" },
	{ "mov $0x80000000, %rax", "48 B8 00 00 00 80 00 00 00 00", "REX.W, B8+rd io" },
	{ "mov %ds, %eax", "8C D8", "8C /r" },
	{ "mov %ax, %ds", "8E D8", "8E /r" },
	{ "mov %ds, (%rax)", "8C 18", "8C /r, always 16 bits" },
	{ "mov (%rax), %es", "8E 00", "8E /r" },
	{ "mov %fs, %rax", "48 8C E0", "REX.W, 8C /r" },
	{ "push %rax", "50", "50+rd" },
	{ "push $5", "6A 05", "6A ib, 64 bits wide" },
	{ "push $1000", "68 E8 03 00 00", "68 id" },
	{ "push (%rax)", "FF 30", "FF /6" },
	{ "push %fs", "0F A0", "0F A0" },
	{ "push %cx", "66 51", "66, 50+rw" },
	{ "pop %r12", "41 5C", "REX.B, 58+rd" },
	{ "pop (%rax)", "8F 00", "8F /0" },
	{ "pop %gs", "0F A9", "0F A9" },
	{ "add $5, %al", "04 05", "ADD AL, imm8 = 04 ib" },
	{ "add $1000, %ax", "66 05 E8 03", "66, 05 iw" },
	{ "add $1000, %eax", "05 E8 03 00 00", "05 id" },
	{ "add $1000, %rax", "48 05 E8 03 00 00", "REX.W, 05 id" },
	{ "add $-1, %eax", "83 C0 FF", "83 /0 ib is shorter" },
	{ "add $0xffffffff, %ecx", "83 C1 FF", "83 /0 ib: -1 in 32 bits" },
	{ "add $0xff80, %cx", "66 83 C1 80", "66, 83 /0 ib: -128 in 16 bits" },
	{ "add $1000, %ecx", "81 C1 E8 03 00 00", "81 /0 id" },
	{ "add $0xffffff7f, %ecx", "81 C1 7F FF FF FF", "81 /0 id: -129 in 32 bits does not fit in 8" },
	{ "add $0xff7f, %cx", "66 81 C1 7F FF", "66, 81 /0 iw: -129 in 16 bits" },
	{ "add %rax, (%rdx)", "48 01 02", "REX.W, 01 /r" },
	{ "or $1000, %eax", "0D E8 03 00 00", "0D id" },
	{ "and $1000, %rax", "48 25 E8 03 00 00", "REX.W, 25 id" },
	{ "sub $1000, %eax", "2D E8 03 00 00", "2D id" },
	{ "or $200, %al", "0C C8", "0C ib" },
	{ "or $1000, %ax", "66 0D E8 03", "66, 0D iw" },
	{ "or $-1000, %rax", "48 0D 18 FC FF FF", "REX.W, 0D id" },
	{ "and $200, %al", "24 C8", "24 ib" },
	{ "and $1000, %ax", "66 25 E8 03", "66, 25 iw" },
	{ "and $1000, %eax", "25 E8 03 00 00", "25 id" },
	{ "sub $200, %al", "2C C8", "2C ib" },
	{ "sub $1000, %ax", "66 2D E8 03", "66, 2D iw" },
	{ "sub $-1000, %rax", "48 2D 18 FC FF FF", "REX.W, 2D id" },
	{ "xor $1000, %ax", "66 35 E8 03", "66, 35 iw" },
	{ "xor $1000, %eax", "35 E8 03 00 00", "35 id" },
	{ "xor $-1000, %rax", "48 35 18 FC FF FF", "REX.W, 35 id" },
	{ "cmp $200, %al", "3C C8", "3C ib" },
	{ "cmp $1000, %ax", "66 3D E8 03", "66, 3D iw" },
	{ "cmp $1000, %eax", "3D E8 03 00 00", "3D id" },
	{ "xor $5, %al", "34 05", "34 ib" },
	{ "cmp $1000, %rax", "48 3D E8 03 00 00", "REX.W, 3D id" },
	{ "adc $0, %rdx", "48 83 D2 00", "REX.W, 83 /2 ib" },
	{ "sbb %eax, %eax", "19 C0", "19 /r" },
	{ "test $1000, %eax", "A9 E8 03 00 00", "A9 id" },
	{ "test $5, %al", "A8 05", "A8 ib" },
	{ "test $1000, %ax", "66 A9 E8 03", "66, A9 iw" },
	{ "test $-1000, %rax", "48 A9 18 FC FF FF", "REX.W, A9 id" },
	{ "test $5, %ecx", "F7 C1 05 00 00 00", "F7 /0 id" },
	{ "test %rax, %rax", "48 85 C0", "REX.W, 85 /r" },
	{ "inc %rax", "48 FF C0", "REX.W, FF /0" },
	{ "dec %cl", "FE C9", "FE /1" },
	{ "neg %eax", "F7 D8", "F7 /3" },
	{ "not %r8", "49 F7 D0", "REX.W and REX.B, F7 /2" },
	{ "mul %rcx", "48 F7 E1", "REX.W, F7 /4" },
	{ "imul %rax, %rdx", "48 0F AF D0", "REX.W, 0F AF /r" },
	{ "imul $5, %eax, %edx", "6B D0 05", "6B /r ib" },
	{ "imul $0xfffffffe, %eax, %edx", "6B D0 FE", "6B /r ib: -2 in 32 bits" },
	{ "imul $5, %rcx", "48 6B C9 05", "6B /r ib" },
	{ "div %ecx", "F7 F1", "F7 /6" },
	{ "idiv %rcx", "48 F7 F9", "REX.W, F7 /7" },
	{ "lea 8(%rax), %rdx", "48 8D 50 08", "REX.W, 8D /r" },
	{ "lea (%rax), %edx", "8D 10", "8D /r" },
	{ "shl $1, %rax", "48 D1 E0", "REX.W, D1 /4" },
	{ "shl $5, %eax", "C1 E0 05", "C1 /4 ib" },
	{ "shr %eax", "D1 E8", "D1 /5" },
	{ "sar %cl, %rdx", "48 D3 FA", "REX.W, D3 /7: %cl does not give the size" },
	{ "sar $1, %cx", "66 D1 F9", "66, D1 /7" },
	{ "sar $1, %rcx", "48 D1 F9", "REX.W, D1 /7" },
	{ "sal $1, %al", "D0 E0", "D0 /4" },
	{ "rol $8, %cx", "66 C1 C1 08", "66, C1 /0 ib" },
	{ "ror %cl, %eax", "D3 C8", "D3 /1" },
	{ "rcl $1, %eax", "D1 D0", "D1 /2" },
	{ "rcr %rax", "48 D1 D8", "REX.W, D1 /3" },
	{ "shld $5, %rax, %rdx", "48 0F A4 C2 05", "REX.W, 0F A4 /r ib" },
	{ "shrd %cl, %eax, (%rdx)", "0F AD 02", "0F AD /r: the size of the register" },
	{ "xchg %rax, %rcx", "48 91", "XCHG with the accumulator = 90+rd" },
	{ "xchg %ecx, %eax", "91", "90+rd" },
	{ "xchg %eax, %ecx", "91", "90+rd, the accumulator first" },
	{ "xchg %ax, %cx", "66 91", "66, 90+rw" },
	{ "xchg %dx, %ax", "66 92", "66, 90+rw, the accumulator last" },
	{ "xchg %r9, %rax", "49 91", "REX.W and REX.B, 90+rd" },
	{ "xchg %eax, %eax", "87 C0", "87 /r: 90 would leave the upper half of rax" },
	{ "xchgl %eax, %eax", "87 C0", "87 /r with the size letter too: it clears the upper half of rax, 90 does not" },
	{ "xchg %rax, %rax", "90", "90" },
	{ "xchg %cl, %dl", "86 CA", "86 /r: reg = cl" },
	{ "xchg (%rax), %ecx", "87 08", "87 /r" },
	{ "xadd %eax, (%rdx)", "0F C1 02", "0F C1 /r" },
	{ "cmpxchg %rcx, (%rdx)", "48 0F B1 0A", "REX.W, 0F B1 /r" },
	{ "bt %rax, %rdx", "48 0F A3 C2", "REX.W, 0F A3 /r" },
	{ "bts $5, %eax", "0F BA E8 05", "0F BA /5 ib" },
	{ "btr %eax, %edx", "0F B3 C2", "0F B3 /r" },
	{ "btc $5, (%rax)", "0F BA 38 05", "0F BA /7 ib, 32 bits without a letter" },
	{ "bsr %eax, %edx", "0F BD D0", "0F BD /r" },
	{ "bsf %rax, %rdx", "48 0F BC D0", "REX.W, 0F BC /r" },
	{ "bswap %rax", "48 0F C8", "REX.W, 0F C8+rd" },
	{ "in %dx, %al", "EC", "EC" },
	{ "in $5, %eax", "E5 05", "E5 ib" },
	{ "out %al, $5", "E6 05", "E6 ib" },
	{ "out %ax, (%dx)", "66 EF", "66 EF" }
};

/*
 * The overrides of %es, %cs, %ss and %ds, whose prefixes are written though 64-bit code ignores them, and the addresses of
 * 32-bit registers.
 *
 * Values referenced: [SDM2] Vol.2 2.1.1 Instruction Prefixes (26, 2E, 36, 3E, 64, 67) and Table 2-2.
 */
static const struct x64_vector address_vectors[] = {
	{ "movl %cs:(%rax), %ecx", "2E 8B 08", "2E = the override as it is written" },
	{ "movb %ss:(%rsi), %al", "36 8A 06", "36" },
	{ "movq %es:8(%r12), %rbx", "26 49 8B 5C 24 08", "26 before REX" },
	{ "movl %ds:(%rax), %eax", "3E 8B 00", "3E" },
	{ "movq %ds:0, %rax", "3E 48 8B 04 25 00 00 00 00", "3E, an absolute address" },
	{ "nopw %cs:0(%rax,%rax,1)", "2E 66 0F 1F 04 00", "the padding a disassembler prints: 66 2E is written 2E 66" },
	{ "jmp *%cs:(%rax)", "2E FF 20", "2E" },
	{ "addl $1000, %es:(%rax)", "26 81 00 E8 03 00 00", "26, 81 /0 id" },
	{ "movl (%esi), %eax", "67 8B 06", "67 = an address of 32 bits" },
	{ "leaq (%edi), %rax", "67 48 8D 07", "67, REX.W" },
	{ "movl 4(%esp), %eax", "67 8B 44 24 04", "67 with a SIB byte" },
	{ "movl (%r8d,%ecx,2), %eax", "67 41 8B 04 48", "67, REX.B" },
	{ "movl (,%r9d,4), %eax", "67 42 8B 04 8D 00 00 00 00", "67, REX.X and no base" },
	{ "jmp *(%eax)", "67 FF 20", "67" },
	{ "movl 5(%eip), %eax", "67 8B 05 05 00 00 00", "67 with rm 101: relative to EIP" },
	{ "movw %fs:(%ebp), %ax", "64 67 66 8B 45 00", "64 67 66: segment, address size, operand size" },
	{ "movq (%eax), %xmm1", "67 F3 0F 7E 08", "67, F3 0F 7E /r" },
	{ "movq %xmm1, %cs:(%rax)", "2E 66 0F D6 08", "2E, 66 0F D6 /r" },
	{ "addl $0xffffffff, (%eax)", "67 83 00 FF", "67, 83 /0 ib" },
	{ "movsbl (%esi), %eax", "67 0F BE 06", "67, 0F BE /r" },
	{ "movsb %es:(%rsi), %eax", "26 0F BE 06", "26, 0F BE /r" }
};

/*
 * LOCK on further instructions: it stands after the other legacy prefixes and before REX.
 *
 * Values referenced: [SDM2] Vol.2 LOCK page, and 2.1.1 Instruction Prefixes, by which the order is free.
 */
static const struct x64_vector lock_vectors[] = {
	{ "lock adcl $5, (%rax)", "F0 83 10 05", "F0, 83 /2 ib" },
	{ "lock adcw $5, (%rax)", "66 F0 83 10 05", "66 F0" },
	{ "lock sbbq %rax, (%rdx)", "F0 48 19 02", "F0, REX.W, 19 /r" },
	{ "lock negl (%rax)", "F0 F7 18", "F0, F7 /3" },
	{ "lock notb (%rax)", "F0 F6 10", "F0, F6 /2" },
	{ "lock btsq $5, (%rax)", "F0 48 0F BA 28 05", "F0, REX.W, 0F BA /5 ib" },
	{ "lock btrl %eax, (%rdx)", "F0 0F B3 02", "F0, 0F B3 /r" },
	{ "lock btcw %ax, (%rdx)", "66 F0 0F BB 02", "66 F0" },
	{ "lock cmpxchg8b (%rax)", "F0 0F C7 08", "F0, 0F C7 /1" },
	{ "lock cmpxchg16b %gs:(%rsi)", "65 F0 48 0F C7 0E", "65 F0" },
	{ "lock xchgl (%rax), %ecx", "F0 87 08", "F0, 87 /r" },
	{ "lock xchgw (%rax), %cx", "66 F0 87 08", "66 F0 with the memory first" },
	{ "lock xchgw %cx, (%rax)", "66 F0 87 08", "66 F0 with the memory last" },
	{ "lock cmpxchg %rcx, (%rdx)", "F0 48 0F B1 0A", "the size from the register" },
	{ "lock add %ax, (%rdx)", "66 F0 01 02", "66 F0" },
	{ "lock incl %cs:(%rax)", "2E F0 FF 00", "2E F0" },
	{ "lock decl (%eax)", "67 F0 FF 08", "67 F0" }
};

/*
 * The high byte registers, whose numbers 4 to 7 are %spl, %bpl, %sil and %dil behind a REX prefix.
 *
 * Values referenced: [SDM2] Vol.2 Table 2-2 (the r8 column) and 3.1.1.1 (+rb), and the opcode table of each instruction.
 */
static const struct x64_vector high_byte_vectors[] = {
	{ "movb %ah, %al", "88 E0", "88 /r with reg 4 = %ah" },
	{ "movb %al, %bh", "88 C7", "rm 7 = %bh" },
	{ "movb %dh, (%rax)", "88 30", "reg 6 = %dh" },
	{ "movb (%rdi,%rsi,4), %ch", "8A 2C B7", "reg 5 = %ch: %dil and %sil in an address need no REX" },
	{ "movb $5, %ah", "B4 05", "B0+r with reg 4" },
	{ "mov %bh, %cl", "88 F9", "the size from the register" },
	{ "testb %ah, %ah", "84 E4", "84 /r" },
	{ "testb $0x40, %ah", "F6 C4 40", "F6 /0 ib: the test of the condition codes of fnstsw" },
	{ "andb $0x45, %ah", "80 E4 45", "80 /4 ib" },
	{ "xorb $0x40, %ah", "80 F4 40", "80 /6 ib" },
	{ "addb %ch, %dh", "00 EE", "00 /r" },
	{ "incb %ah", "FE C4", "FE /0" },
	{ "notb %bh", "F6 D7", "F6 /2" },
	{ "shrb $3, %ch", "C0 ED 03", "C0 /5 ib" },
	{ "shl %cl, %dh", "D2 E6", "D2 /4" },
	{ "mulb %ah", "F6 E4", "F6 /4" },
	{ "sete %ah", "0F 94 C4", "0F 94 /0" },
	{ "movzbl %ah, %eax", "0F B6 C4", "0F B6 /r" },
	{ "movsbw %bh, %cx", "66 0F BE CF", "66 0F BE /r" },
	{ "movzb %dh, %esi", "0F B6 F6", "movzbl by the register" },
	{ "xaddb %ah, (%rdx)", "0F C0 22", "0F C0 /r" },
	{ "lock cmpxchgb %ch, (%rdx)", "F0 0F B0 2A", "F0 0F B0 /r" },
	{ "crc32b %ah, %eax", "F2 0F 38 F0 C4", "F2 0F 38 F0 /r" },
	{ "movb %fs:4(%ebx), %ah", "64 67 8A 63 04", "64 67 8A /r" }
};

/*
 * The bit counts, the byte swapping moves, the checksum, the prefetches and the instructions without operands that came after the
 * first set, and those that look at a segment selector.
 *
 * Values referenced: [SDM2] Vol.2 the opcode table of each instruction's page.
 */
static const struct x64_vector extension_vectors[] = {
	{ "popcntw %ax, %cx", "66 F3 0F B8 C8", "66 F3 0F B8 /r" },
	{ "popcntl %eax, %ecx", "F3 0F B8 C8", "F3 0F B8 /r" },
	{ "popcntq (%r9), %r10", "F3 4D 0F B8 11", "F3 REX.WRB 0F B8 /r" },
	{ "popcnt %rax, %rdx", "F3 48 0F B8 D0", "the size from the register" },
	{ "tzcntw %ax, %cx", "66 F3 0F BC C8", "66 F3 0F BC /r" },
	{ "tzcntl %eax, %ecx", "F3 0F BC C8", "F3 0F BC /r" },
	{ "tzcntq (%r9), %r10", "F3 4D 0F BC 11", "F3 REX.WRB 0F BC /r" },
	{ "tzcnt %rax, %rdx", "F3 48 0F BC D0", "the size from the register" },
	{ "lzcntw %ax, %cx", "66 F3 0F BD C8", "66 F3 0F BD /r" },
	{ "lzcntl %eax, %ecx", "F3 0F BD C8", "F3 0F BD /r" },
	{ "lzcntq (%r9), %r10", "F3 4D 0F BD 11", "F3 REX.WRB 0F BD /r" },
	{ "lzcnt %rax, %rdx", "F3 48 0F BD D0", "the size from the register" },
	{ "prefetchnta (%rax)", "0F 18 00", "0F 18 /0" },
	{ "prefetcht0 64(%rdi)", "0F 18 4F 40", "0F 18 /1" },
	{ "prefetcht1 (%r8)", "41 0F 18 10", "0F 18 /2" },
	{ "prefetcht2 (%rax,%rcx,2)", "0F 18 1C 48", "0F 18 /3" },
	{ "prefetch (%rax)", "0F 0D 00", "0F 0D /0" },
	{ "prefetchw 8(%r12)", "41 0F 0D 4C 24 08", "0F 0D /1" },
	{ "prefetchwt1 (%rax)", "0F 0D 10", "0F 0D /2" },
	{ "clflushopt (%rdi)", "66 0F AE 3F", "66 0F AE /7" },
	{ "crc32b %al, %ecx", "F2 0F 38 F0 C8", "F2 0F 38 F0 /r" },
	{ "crc32b (%rsi), %rax", "F2 48 0F 38 F0 06", "REX.W: the sum in 64 bits" },
	{ "crc32w (%rsi), %eax", "66 F2 0F 38 F1 06", "66 F2 0F 38 F1 /r" },
	{ "crc32l %esi, %eax", "F2 0F 38 F1 C6", "F2 0F 38 F1 /r" },
	{ "crc32q (%rsi), %rax", "F2 48 0F 38 F1 06", "F2 REX.W 0F 38 F1 /r" },
	{ "crc32 %sil, %eax", "F2 40 0F 38 F0 C6", "the size of the source, and a REX for %sil" },
	{ "crc32 %rdx, %rax", "F2 48 0F 38 F1 C2", "the size of the source" },
	{ "movbew (%rax), %cx", "66 0F 38 F0 08", "66 0F 38 F0 /r" },
	{ "movbel %ecx, (%rax)", "0F 38 F1 08", "0F 38 F1 /r" },
	{ "movbeq %r9, 8(%rax)", "4C 0F 38 F1 48 08", "REX.WR 0F 38 F1 /r" },
	{ "movbeq 8(%rax), %r9", "4C 0F 38 F0 48 08", "REX.WR 0F 38 F0 /r" },
	{ "movbe %ax, (%rdi)", "66 0F 38 F1 07", "the size from the register" },
	{ "endbr64", "F3 0F 1E FA", "F3 0F 1E FA" },
	{ "endbr32", "F3 0F 1E FB", "F3 0F 1E FB" },
	{ "rdtscp", "0F 01 F9", "0F 01 F9" },
	{ "lahf", "9F", "9F" },
	{ "sahf", "9E", "9E" },
	{ "xlat", "D7", "D7" },
	{ "xlatb", "D7", "D7, the name with the letter" },
	{ "emms", "0F 77", "0F 77" },
	{ "invd", "0F 08", "0F 08" },
	{ "fwait", "9B", "9B" },
	{ "wait", "9B", "9B, the other name" },
	{ "larw %ax, %cx", "66 0F 02 C8", "66 0F 02 /r" },
	{ "larl %eax, %ecx", "0F 02 C8", "0F 02 /r" },
	{ "larl (%rax), %ecx", "0F 02 08", "0F 02 /r, 16 bits of memory" },
	{ "lar %ax, %cx", "66 0F 02 C8", "the size from the destination" },
	{ "lslw (%rax), %cx", "66 0F 03 08", "66 0F 03 /r" },
	{ "lsll %r9d, %ecx", "41 0F 03 C9", "REX.B 0F 03 /r" },
	{ "lsl %eax, %edx", "0F 03 D0", "the size from the register" },
	{ "verr %ax", "0F 00 E0", "0F 00 /4" },
	{ "verw (%rsp)", "0F 00 2C 24", "0F 00 /5" },
	{ "verrw %cx", "0F 00 E1", "the name with the letter" },
	{ "verww %cx", "0F 00 E9", "the name with the letter" },
	{ "larq (%rax), %rcx", "48 0F 02 08", "REX.W 0F 02 /r" },
	{ "lslq %rax, %rcx", "48 0F 03 C8", "REX.W 0F 03 /r" }
};

/*
 * The prefix words: alone in a statement they are their bytes, and before an instruction they stand first, in their order.
 *
 * Values referenced: [SDM2] Vol.2 2.1.1 Instruction Prefixes and 2.2.1 REX Prefixes.
 */
static const struct x64_vector prefix_vectors[] = {
	{ "lock; cmpxchgl %ecx, (%rdx)", "F0 0F B1 0A", "F0, the statement that follows 0F B1 /r" },
	{ "lock; addl $0, (%rsp)", "F0 83 04 24 00", "F0 83 /0 ib" },
	{ "rep; nop", "F3 90", "F3 90: pause" },
	{ "cs lock", "2E F0", "2E F0" },
	{ "data16", "66", "66" },
	{ "addr32", "67", "67" },
	{ "rex64", "48", "48" },
	{ "gs", "65", "65" },
	{ "data16 rex64", "66 48", "66 48" },
	{ "rep nop", "F3 90", "F3 90: pause" },
	{ "repne ret", "F2 C3", "F2 C3" },
	{ "rep bsf %eax, %ecx", "F3 0F BC C8", "F3 0F BC /r: tzcnt" },
	{ "rep bsrq %rax, %rcx", "F3 48 0F BD C8", "F3 REX.W 0F BD /r: lzcnt" },
	{ "repz bsfw %ax, %cx", "F3 66 0F BC C8", "F3 66 0F BC /r: the repeat prefix first" },
	{ "data16 nop", "66 90", "66 90" },
	{ "data16 pushq $1", "66 6A 01", "66 6A ib: an immediate of a byte keeps its size" },
	{ "data16 addq $1000, %rax", "66 48 05 E8 03 00 00", "66 means nothing beside REX.W: ADD RAX,imm32 = REX.W 05 id" },
	{ "data16 rex64 addl $1000, %ecx", "66 48 81 C1 E8 03 00 00", "the same with the W bit of rex64" },
	{ "cs data16 lock addq $0x12345678, 0x12345678(%r8,%r9,4)", "2E 66 F0 4B 81 84 88 78 56 34 12 78 56 34 12", "15 bytes, the most there are" },
	{ "rex64 addw $1, %cx", "66 48 83 C1 01", "an immediate of a byte keeps its size" },
	{ "rex64 retw $8", "66 48 C2 08 00", "C2 iw in every size" },
	{ "addr32 nop", "67 90", "67 90" },
	{ "addr32 movb %al, (%edi)", "67 88 07", "67 once: the address has it" },
	{ "addr32 movsb", "67 A4", "67 A4: the 32-bit addresses" },
	{ "addr32 movsb (%esi), (%edi)", "67 A4", "67 once: the addresses have it" },
	{ "rex64 fxsave (%rax)", "48 0F AE 00", "REX.W 0F AE /0: fxsave64" },
	{ "rex64 sysret", "48 0F 07", "REX.W 0F 07: sysretq" },
	{ "rex64 movl %eax, %ecx", "48 89 C1", "REX.W 89 /r" },
	{ "rex64 addl %r8d, (%rdx)", "4C 01 02", "one REX byte, W and R" },
	{ "fs movsb", "64 A4", "64 A4" },
	{ "gs lodsq", "65 48 AD", "65 48 AD" },
	{ "cs nop", "2E 90", "2E 90" },
	{ "ds jmp *%rax", "3E FF E0", "3E FF /4: a jump that is not tracked" },
	{ "cs retq", "2E C3", "2E C3" },
	{ "gs lock incl (%rax)", "65 F0 FF 00", "65 F0 FF /0" },
	{ "cs rep movsl", "2E F3 A5", "2E F3 A5" },
	{ "data16 lock addl $1, (%rdi)", "66 F0 83 07 01", "66 F0 83 /0 ib" },
	{ "es", "26", "26" },
	{ "ss movl %eax, %ecx", "36 89 C1", "36, which 64-bit code ignores" },
	{ "data16 cs addr32 nop", "66 2E 67 90", "the words in their order" }
};

/*
 * The same instructions with a symbol: the relocations of the 8-bit branches, of 32-bit addresses and of bare mnemonics.
 */
static const struct x64_reloc_vector other_reloc_vectors[] = {
	{ "loop foo", "E2 00", 1, { { 15, 1, -1, "foo" }, { 0, 0, 0, NULL } }, "LOOP rel8 = E2 cb: PC8 (15), the field is 1 byte before the end" },
	{ "jrcxz foo+4", "E3 00", 1, { { 15, 1, 3, "foo" }, { 0, 0, 0, NULL } }, "JRCXZ rel8 = E3 cb: addend 4-1" },
	{ "jecxz foo", "67 E3 00", 1, { { 15, 2, -1, "foo" }, { 0, 0, 0, NULL } }, "67 before E3" },
	{ "movl foo(%eax), %eax", "67 8B 80 00 00 00 00", 1, { { 10, 3, 0, "foo" }, { 0, 0, 0, NULL } }, "an address of 32 bits is not sign-extended: R_X86_64_32 (10)" },
	{ "movl foo(,%ecx,4), %eax", "67 8B 04 8D 00 00 00 00", 1, { { 10, 4, 0, "foo" }, { 0, 0, 0, NULL } }, "no base: R_X86_64_32 (10)" },
	{ "movl foo(%eip), %eax", "67 8B 05 00 00 00 00", 1, { { 2, 3, -4, "foo" }, { 0, 0, 0, NULL } }, "relative to EIP: PC32 (2)" },
	{ "movl %cs:foo, %eax", "2E 8B 04 25 00 00 00 00", 1, { { 11, 4, 0, "foo" }, { 0, 0, 0, NULL } }, "an absolute address of 64 bits: R_X86_64_32S (11)" },
	{ "mov $foo, %rax", "48 C7 C0 00 00 00 00", 1, { { 11, 3, 0, "foo" }, { 0, 0, 0, NULL } }, "the size of the register: R_X86_64_32S (11)" },
	{ "mov $foo, %eax", "B8 00 00 00 00", 1, { { 10, 1, 0, "foo" }, { 0, 0, 0, NULL } }, "MOV r32, imm32: R_X86_64_32 (10)" },
	{ "mov foo@GOTPCREL(%rip), %rax", "48 8B 05 00 00 00 00", 1, { { 42, 3, -4, "foo" }, { 0, 0, 0, NULL } }, "the GOT load a linker may relax: REX_GOTPCRELX (42)" },
	{ "add $foo, %eax", "05 00 00 00 00", 1, { { 10, 1, 0, "foo" }, { 0, 0, 0, NULL } }, "ADD EAX, imm32 = 05 id" },
	{ "lcalll *foo(%rip)", "FF 1D 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "FF /3 with a RIP base" }
};

/*
 * Instructions whose fields hold symbols: the bytes, and the relocations that fill them.
 */
static const struct x64_reloc_vector reloc_vectors[] = {
	{ "call foo", "E8 00 00 00 00", 1, { { 4, 1, -4, "foo" }, { 0, 0, 0, NULL } }, "CALL rel32 = E8 cd; PLT32 (4) at the field, addend -4: the field is 4 bytes before the end" },
	{ "call foo+16", "E8 00 00 00 00", 1, { { 2, 1, +12, "foo" }, { 0, 0, 0, NULL } }, "a place that is no function: PC32 (2), addend 16-4" },
	{ "callq foo-1", "E8 00 00 00 00", 1, { { 2, 1, -5, "foo" }, { 0, 0, 0, NULL } }, "PC32, addend -1-4" },
	{ "call foo@PLT+16", "E8 00 00 00 00", 1, { { 4, 1, +12, "foo" }, { 0, 0, 0, NULL } }, "PLT32, which @PLT asks for" },
	{ "call foo@PLT", "E8 00 00 00 00", 1, { { 4, 1, -4, "foo" }, { 0, 0, 0, NULL } }, "@PLT is PLT32 too" },
	{ "jmp foo", "E9 00 00 00 00", 1, { { 4, 1, -4, "foo" }, { 0, 0, 0, NULL } }, "JMP rel32 = E9 cd" },
	{ "jmp foo+4", "E9 00 00 00 00", 1, { { 2, 1, +0, "foo" }, { 0, 0, 0, NULL } }, "PC32, addend 4-4" },
	{ "jmp foo@PLT+4", "E9 00 00 00 00", 1, { { 4, 1, +0, "foo" }, { 0, 0, 0, NULL } }, "PLT32, which @PLT asks for" },
	{ "jmp foo@PLT", "E9 00 00 00 00", 1, { { 4, 1, -4, "foo" }, { 0, 0, 0, NULL } }, "PLT32" },
	{ "jne foo", "0F 85 00 00 00 00", 1, { { 4, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; PLT32 (4), as for JMP" },
	{ "je foo", "0F 84 00 00 00 00", 1, { { 4, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "cc e = 4" },
	{ "jg foo", "0F 8F 00 00 00 00", 1, { { 4, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "cc g = 15" },
	{ "jne foo+4", "0F 85 00 00 00 00", 1, { { 2, 2, +0, "foo" }, { 0, 0, 0, NULL } }, "a place that is no function: PC32 (2), addend 4-4" },
	{ "je foo-2", "0F 84 00 00 00 00", 1, { { 2, 2, -6, "foo" }, { 0, 0, 0, NULL } }, "PC32, addend -2-4" },
	{ "jne foo@PLT+4", "0F 85 00 00 00 00", 1, { { 4, 2, +0, "foo" }, { 0, 0, 0, NULL } }, "PLT32, which @PLT asks for" },
	{ "jne foo@PLT", "0F 85 00 00 00 00", 1, { { 4, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "PLT32, as without @PLT" },
	{ "leaq foo(%rip), %rax", "48 8D 05 00 00 00 00", 1, { { 2, 3, -4, "foo" }, { 0, 0, 0, NULL } }, "RIP-relative: mod 00 rm 101; PC32 at the disp32, addend -4" },
	{ "orpd foo(%rip), %xmm0", "66 0F 56 05 00 00 00 00", 1, { { 2, 4, -4, "foo" }, { 0, 0, 0, NULL } }, "66 0F 56 /r with a RIP base: the disp32 is at byte 4" },
	{ "leaq foo+8(%rip), %rax", "48 8D 05 00 00 00 00", 1, { { 2, 3, +4, "foo" }, { 0, 0, 0, NULL } }, "addend 8-4" },
	{ "movq foo(%rip), %r9", "4C 8B 0D 00 00 00 00", 1, { { 2, 3, -4, "foo" }, { 0, 0, 0, NULL } }, "REX.W+R; ModRM 00 001 101" },
	{ "movl $1, foo(%rip)", "C7 05 00 00 00 00 01 00 00 00", 1, { { 2, 2, -8, "foo" }, { 0, 0, 0, NULL } }, "the imm32 follows the disp32: the distance to the end is 8" },
	{ "movb $1, foo(%rip)", "C6 05 00 00 00 00 01", 1, { { 2, 2, -5, "foo" }, { 0, 0, 0, NULL } }, "an imm8 follows: -5" },
	{ "movq $1, foo(%rip)", "48 C7 05 00 00 00 00 01 00 00 00", 1, { { 2, 3, -8, "foo" }, { 0, 0, 0, NULL } }, "imm32: -8" },
	{ "addq $1000, foo(%rip)", "48 81 05 00 00 00 00 E8 03 00 00", 1, { { 2, 3, -8, "foo" }, { 0, 0, 0, NULL } }, "imm32: -8" },
	{ "cmpb $1, foo+2(%rip)", "80 3D 00 00 00 00 01", 1, { { 2, 2, -3, "foo" }, { 0, 0, 0, NULL } }, "80 /7 ib; addend 2-5" },
	{ "movq foo@GOTPCREL(%rip), %rax", "48 8B 05 00 00 00 00", 1, { { 42, 3, -4, "foo" }, { 0, 0, 0, NULL } }, "a 64-bit GOT load is REX_GOTPCRELX (42)" },
	{ "movq foo@GOTPCREL(%rip), %r12", "4C 8B 25 00 00 00 00", 1, { { 42, 3, -4, "foo" }, { 0, 0, 0, NULL } }, "REX.W+R; ModRM 00 100 101" },
	{ "movl foo@GOTPCREL(%rip), %eax", "8B 05 00 00 00 00", 1, { { 9, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "any other use is GOTPCREL (9)" },
	{ "leaq foo@GOTPCREL(%rip), %rax", "48 8D 05 00 00 00 00", 1, { { 9, 3, -4, "foo" }, { 0, 0, 0, NULL } }, "GOTPCREL" },
	{ "call *foo@GOTPCREL(%rip)", "FF 15 00 00 00 00", 1, { { 9, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "FF /2 with RIP base" },
	{ "movq $foo, %rax", "48 C7 C0 00 00 00 00", 1, { { 11, 3, +0, "foo" }, { 0, 0, 0, NULL } }, "a symbol in a 64-bit immediate is R_X86_64_32S (11)" },
	{ "movq $foo+4, %rax", "48 C7 C0 00 00 00 00", 1, { { 11, 3, +4, "foo" }, { 0, 0, 0, NULL } }, "addend 4" },
	{ "movl $foo, %eax", "B8 00 00 00 00", 1, { { 10, 1, +0, "foo" }, { 0, 0, 0, NULL } }, "MOV r32,imm32 is zero extended: R_X86_64_32 (10)" },
	{ "movl $foo, (%rax)", "C7 00 00 00 00 00", 1, { { 10, 2, +0, "foo" }, { 0, 0, 0, NULL } }, "C7 /0 id: the operand is 32 bits wide, so the immediate is not sign-extended: R_X86_64_32 (10)" },
	{ "addl $foo, %eax", "05 00 00 00 00", 1, { { 10, 1, +0, "foo" }, { 0, 0, 0, NULL } }, "05 id on a 32-bit operand: R_X86_64_32 (10)" },
	{ "cmpl $foo+4, 8(%rbx)", "81 7B 08 00 00 00 00", 1, { { 10, 3, +4, "foo" }, { 0, 0, 0, NULL } }, "81 /7 id, disp8 before the immediate: R_X86_64_32 (10), addend 4" },
	{ "addq $foo, %rax", "48 05 00 00 00 00", 1, { { 11, 2, +0, "foo" }, { 0, 0, 0, NULL } }, "the 64-bit form sign-extends: R_X86_64_32S (11)" },
	{ "movabsq $foo+8, %rax", "48 B8 00 00 00 00 00 00 00 00", 1, { { 1, 2, +8, "foo" }, { 0, 0, 0, NULL } }, "R_X86_64_64 (1)" },
	{ "movabs $foo, %rcx", "48 B9 00 00 00 00 00 00 00 00", 1, { { 1, 2, +0, "foo" }, { 0, 0, 0, NULL } }, "movabs without the suffix is movabsq: REX.W B8+r, R_X86_64_64 (1)" },
	{ "addq $foo, %rax", "48 05 00 00 00 00", 1, { { 11, 2, +0, "foo" }, { 0, 0, 0, NULL } }, "05 id with a symbol" },
	{ "pushq $foo", "68 00 00 00 00", 1, { { 11, 1, +0, "foo" }, { 0, 0, 0, NULL } }, "PUSH imm32 sign-extends to 64 bits: R_X86_64_32S (11)" },
	{ "movl foo, %eax", "8B 04 25 00 00 00 00", 1, { { 11, 3, +0, "foo" }, { 0, 0, 0, NULL } }, "absolute: mod 00 rm 100, SIB 00 100 101, disp32: R_X86_64_32S" },
	{ "movl foo+4(,%rax,4), %ebx", "8B 1C 85 00 00 00 00", 1, { { 11, 3, +4, "foo" }, { 0, 0, 0, NULL } }, "no base: mod 00 rm 100, SIB 10 000 101" },
	{ "movl foo(%rax), %ebx", "8B 98 00 00 00 00", 1, { { 11, 2, +0, "foo" }, { 0, 0, 0, NULL } }, "base with a symbol: mod 10, disp32" },
	{ "movl %ecx, foo(%rax,%rdx,2)", "89 8C 50 00 00 00 00", 1, { { 11, 3, +0, "foo" }, { 0, 0, 0, NULL } }, "ModRM 10 001 100, SIB 01 010 000" },
	{ ".byte foo", "00", 1, { { 14, 0, +0, "foo" }, { 0, 0, 0, NULL } }, "data of 1 byte: R_X86_64_8 (14)" },
	{ ".short foo", "00 00", 1, { { 12, 0, +0, "foo" }, { 0, 0, 0, NULL } }, "R_X86_64_16 (12)" },
	{ ".long foo", "00 00 00 00", 1, { { 10, 0, +0, "foo" }, { 0, 0, 0, NULL } }, "R_X86_64_32 (10)" },
	{ ".quad foo", "00 00 00 00 00 00 00 00", 1, { { 1, 0, +0, "foo" }, { 0, 0, 0, NULL } }, "R_X86_64_64 (1)" },
	{ ".long foo - .", "00 00 00 00", 1, { { 2, 0, +0, "foo" }, { 0, 0, 0, NULL } }, "the difference with the current place: PC32 (2)" },
	{ ".quad foo - .", "00 00 00 00 00 00 00 00", 1, { { 24, 0, +0, "foo" }, { 0, 0, 0, NULL } }, "PC64 (24)" },
};

/*
 * Thread-local storage operands and data: the relocations of the offsets and the general dynamic sequence.
 */
static const struct x64_reloc_vector tls_vectors[] = {
	{ "movq %fs:foo@tpoff, %rax", "64 48 8B 04 25 00 00 00 00", 1, { { 23, 5, +0, "foo" }, { 0, 0, 0, NULL } }, "TPOFF32 (23) in an absolute fs address" },
	{ "leaq foo@tpoff(%rax), %rbx", "48 8D 98 00 00 00 00", 1, { { 23, 3, +0, "foo" }, { 0, 0, 0, NULL } }, "TPOFF32 in the disp32 of a base register" },
	{ "movq foo@gottpoff(%rip), %rax", "48 8B 05 00 00 00 00", 1, { { 22, 3, -4, "foo" }, { 0, 0, 0, NULL } }, "GOTTPOFF (22)" },
	{ "leaq foo@tlsgd(%rip), %rdi", "48 8D 3D 00 00 00 00", 1, { { 19, 3, -4, "foo" }, { 0, 0, 0, NULL } }, "TLSGD (19)" },
	{ "leaq foo@tlsld(%rip), %rdi", "48 8D 3D 00 00 00 00", 1, { { 20, 3, -4, "foo" }, { 0, 0, 0, NULL } }, "TLSLD (20)" },
	{ "movl $foo@tpoff, %eax", "C7 C0 00 00 00 00", 1, { { 23, 2, +0, "foo" }, { 0, 0, 0, NULL } }, "an immediate of an offset: TPOFF32 (23)" },
	{ "addq $foo@tpoff, %rax", "48 05 00 00 00 00", 1, { { 23, 2, +0, "foo" }, { 0, 0, 0, NULL } }, "TPOFF32" },
	{ "movq %fs:foo@dtpoff, %rax", "64 48 8B 04 25 00 00 00 00", 1, { { 21, 5, +0, "foo" }, { 0, 0, 0, NULL } }, "DTPOFF32 (21)" },
	{ ".long foo@dtpoff", "00 00 00 00", 1, { { 21, 0, +0, "foo" }, { 0, 0, 0, NULL } }, "data: DTPOFF32" },
	{ ".quad foo@dtpoff", "00 00 00 00 00 00 00 00", 1, { { 17, 0, +0, "foo" }, { 0, 0, 0, NULL } }, "data: DTPOFF64 (17)" },
	{ ".byte 0x66\nleaq foo@tlsgd(%rip), %rdi\n.short 0x6666\n.byte 0x48\ncall __tls_get_addr@PLT", "66 48 8D 3D 00 00 00 00 66 66 48 E8 00 00 00 00", 2, { { 19, 4, -4, "foo" }, { 4, 12, -4, "__tls_get_addr" } }, "the 16 byte general dynamic sequence: 1 + 7 + 2 + 1 + 5; TLSGD at 1+3, PLT32 at 1+7+2+1+1" },
};

/*
 * Small programs with local labels, which the assembler resolves, and labels it must leave to the linker.
 */
static const struct x64_reloc_vector program_vectors[] = {
	{ "1:\npause\njmp 1b", "F3 90 EB FC", 0, { { 0, 0, 0, NULL }, { 0, 0, 0, NULL } }, "_start's loop: PAUSE 2 bytes, then the short JMP at offset 2 back to offset 0: 0 - (2+2) = -4 = FC" },
	{ "popq %rdx\nmovq $169, %rax\nsyscall\npushq %rdx\ncmpq $-4095, %rax\njae 1f\nret\n1: movq %rax, %rdi\njmp __vfork_error", "5A 48 C7 C0 A9 00 00 00 0F 05 52 48 3D 01 F0 FF FF 73 01 C3 48 89 C7 E9 00 00 00 00", 1, { { 4, 24, -4, "__vfork_error" }, { 0, 0, 0, NULL } }, "vfork: the short JAE at 17 is 2 bytes, RET at 19, the label at 20: rel8 = 20 - 19 = 1; JMP to another object keeps rel32, its PLT32 at 20+3+1" },
	{ "jmp 1f\nnop\n1: nop", "EB 01 90 90", 0, { { 0, 0, 0, NULL }, { 0, 0, 0, NULL } }, "forward: the label at 3 is after the short JMP (2 bytes) and a NOP: rel8 = 3 - 2 = 1" },
	{ "call 1f\n1: ret", "E8 00 00 00 00 C3", 0, { { 0, 0, 0, NULL }, { 0, 0, 0, NULL } }, "CALL to the next instruction: rel32 0" },
	{ "foo: nop\nmovq foo@GOTPCREL(%rip), %rax", "90 48 8B 05 00 00 00 00", 1, { { 42, 4, -4, NULL }, { 0, 0, 0, NULL } }, "a local symbol still needs the GOT entry: the relocation stays (against the section symbol, addend S+k-4 with S=0)" },
	{ "foo: nop\nleaq foo(%rip), %rax", "90 48 8D 05 F8 FF FF FF", 0, { { 0, 0, 0, NULL }, { 0, 0, 0, NULL } }, "a local target in the same section is resolved: foo at 0, field end at 8: 0 - 8 = -8" },
	{ ".code16\ncli\nxorw %ax, %ax\nmovw %ax, %ds\nlgdt 0x8060\nmovl %eax, %cr3\nmovl %cr4, %eax\norl $0x20, %eax\nljmpl *0x8070\n.code64\nnop", "FA 31 C0 8E D8 0F 01 16 60 80 0F 22 D8 0F 20 E0 66 83 C8 20 66 FF 2E 70 80 90", 0, { { 0, 0, 0, NULL }, { 0, 0, 0, NULL } }, "16-bit code of an AP start-up: no 66 on the 16-bit forms, a disp16 for lgdt and ljmpl, 66 on the 32-bit ones but not on the moves of %crN; then 64-bit again (LLVM writes the same)" },
	{ ".code32\nmovl $ext, %eax\ncall ext", "B8 00 00 00 00 E8 00 00 00 00", 2, { { 10, 1, +0, "ext" }, { 2, 6, -4, "ext" } }, "32-bit code: the i386 fields with the x86_64 types of the same calculation, 32 (10) and PC32 (2)" },
	{ ".code16\ncall ext\nmovw $ext, %ax", "E8 00 00 B8 00 00", 2, { { 13, 1, -2, "ext" }, { 12, 4, +0, "ext" } }, "16-bit code: a rel16 is PC16 (13), addend -2, and an imm16 is 16 (12)" },
	{ ".code16\njmp 1f\nnop\n1: nop", "E9 01 00 90 90", 0, { { 0, 0, 0, NULL }, { 0, 0, 0, NULL } }, "one pass: the near form of a 16-bit jump, E9 cw, to the label at 4: 4 - 3 = 1" },
	{ ".code32\nmovl $(1f - 2f), %eax\n1: nop\n2: nop", "B8 FF FF FF FF 90 90", 0, { { 0, 0, 0, NULL }, { 0, 0, 0, NULL } }, "a negative distance in a 32-bit field: -1" },
	{ ".code16\nnop\n.balign 4\n.code64\nnop", "90 8D 74 00 90", 0, { { 0, 0, 0, NULL }, { 0, 0, 0, NULL } }, "the padding of 16-bit code is the i386 encoder's: 8D 74 00 for three bytes" },
	{ ".code16gcc\npushl $4\n.code64\npushq $4", "66 6A 04 6A 04", 0, { { 0, 0, 0, NULL }, { 0, 0, 0, NULL } }, ".code16gcc: 66 for the 32-bit push; back in 64-bit code none" },
};


/*
 * The conditions with every name the assembler accepts for them, and the tttn code each stands for.
 *
 * Values referenced: [SDM2] Vol.2 Jcc instruction page (the condition names and
 * their synonyms) and Appendix B.1.4.7, Table B-10 (the tttn codes).
 */
static const struct {
	const char *name;
	unsigned code;
} condition_cases[] = {
	{ "o", 0 }, { "no", 1 }, { "b", 2 }, { "c", 2 }, { "nae", 2 },
	{ "ae", 3 }, { "nb", 3 }, { "nc", 3 }, { "e", 4 }, { "z", 4 },
	{ "ne", 5 }, { "nz", 5 }, { "be", 6 }, { "na", 6 }, { "a", 7 },
	{ "nbe", 7 }, { "s", 8 }, { "ns", 9 }, { "p", 10 }, { "pe", 10 },
	{ "np", 11 }, { "po", 11 }, { "l", 12 }, { "nge", 12 }, { "ge", 13 },
	{ "nl", 13 }, { "le", 14 }, { "ng", 14 }, { "g", 15 }, { "nle", 15 }
};

/*
 * The arithmetic and logic instructions with the opcode of their register form and the /digit of their immediate form.
 *
 * Values referenced: [SDM2] Vol.2 ADD, OR, AND, SUB, XOR and CMP instruction pages: the MR form is
 * the base opcode (00 for add, 08 or, 20 and, 28 sub, 30 xor, 38 cmp), the RM form base+2, and
 * 80, 81 and 83 take the digit /0, /1, /4, /5, /6 and /7.
 */
static const struct {
	const char *name;
	unsigned base;
	unsigned digit;
} alu_cases[] = {
	{ "add", 0x00, 0 }, { "or", 0x08, 1 }, { "and", 0x20, 4 },
	{ "sub", 0x28, 5 }, { "xor", 0x30, 6 }, { "cmp", 0x38, 7 }
};

/*
 * The shifts with the /digit of their opcode extension.
 *
 * Values referenced: [SDM2] Vol.2 SAL/SAR/SHL/SHR instruction page: SHL /4, SHR /5, SAR /7.
 */
static const struct {
	const char *name;
	unsigned digit;
} shift_cases[] = {
	{ "shl", 4 }, { "shr", 5 }, { "sar", 7 }
};

/*
 * The two-operand SSE instructions between XMM registers with their mandatory prefix and second opcode byte.
 *
 * Values referenced: [SDM2] Vol.2 ADDSS/ADDSD, SUBSS/SUBSD, MULSS/MULSD, DIVSS/DIVSD, UCOMISS/UCOMISD,
 * XORPS, CVTSS2SD, CVTSD2SS, MOVSS, MOVSD and MOVAPS pages (the register-load form).
 */
static const struct {
	const char *name;
	unsigned prefix;
	unsigned opcode;
} sse_cases[] = {
	{ "addss", 0xF3, 0x58 }, { "addsd", 0xF2, 0x58 },
	{ "subss", 0xF3, 0x5C }, { "subsd", 0xF2, 0x5C },
	{ "mulss", 0xF3, 0x59 }, { "mulsd", 0xF2, 0x59 },
	{ "divss", 0xF3, 0x5E }, { "divsd", 0xF2, 0x5E },
	{ "ucomiss", 0, 0x2E }, { "ucomisd", 0x66, 0x2E },
	{ "xorps", 0, 0x57 },
	{ "cvtss2sd", 0xF3, 0x5A }, { "cvtsd2ss", 0xF2, 0x5A },
	{ "movss", 0xF3, 0x10 }, { "movsd", 0xF2, 0x10 }, { "movaps", 0, 0x28 }
};

/*
 * The x87 register-form instructions with their two opcode bytes (the second has the register number added).
 *
 * Values referenced: [SDM2] Vol.2 FADD, FSUB, FMUL, FDIV, FUCOMIP, FLD and FSTP pages.
 */
static const struct {
	const char *text;
	unsigned first;
	unsigned second;
} x87_register_cases[] = {
	{ "fadd %%st(%u), %%st", 0xD8, 0xC0 },
	{ "fsub %%st(%u), %%st", 0xD8, 0xE0 },
	{ "fmul %%st(%u), %%st", 0xD8, 0xC8 },
	{ "fdiv %%st(%u), %%st", 0xD8, 0xF0 },
	{ "fucomip %%st(%u), %%st", 0xDF, 0xE8 },
	{ "fld %%st(%u)", 0xD9, 0xC0 },
	{ "fstp %%st(%u)", 0xDD, 0xD8 }
};

/*
 * The cases of the fixup writer: the field of each relocation type with the edges of its range.
 *
 * Values referenced: [X64] 4.4.1 Table 4.9 (the size of each field and whether it is signed).
 */
static const struct fixup_case fixup_cases[] = {
	{ 14, 1, 255, 0, "FF" }, { 14, 1, -128, 0, "80" }, { 14, 1, 256, -1, NULL }, { 14, 1, -129, -1, NULL },
	{ 12, 2, 65535, 0, "FF FF" }, { 12, 2, -32768, 0, "00 80" }, { 12, 2, 65536, -1, NULL }, { 12, 2, -32769, -1, NULL },
	{ 10, 4, 4294967295, 0, "FF FF FF FF" }, { 10, 4, 0, 0, "00 00 00 00" }, { 10, 4, -1, 0, "FF FF FF FF" }, { 10, 4, -2147483649, -1, NULL }, { 10, 4, 4294967296, -1, NULL },
	{ 11, 4, 2147483647, 0, "FF FF FF 7F" }, { 11, 4, -2147483647 - 1, 0, "00 00 00 80" }, { 11, 4, 2147483648, -1, NULL }, { 11, 4, -2147483649, -1, NULL },
	{ 1, 8, -1, 0, "FF FF FF FF FF FF FF FF" }, { 1, 8, 0x123456789ABCDEF0, 0, "F0 DE BC 9A 78 56 34 12" },
	{ 15, 1, 127, 0, "7F" }, { 15, 1, -128, 0, "80" }, { 15, 1, 128, -1, NULL }, { 15, 1, -129, -1, NULL },
	{ 13, 2, 32767, 0, "FF 7F" }, { 13, 2, -32768, 0, "00 80" }, { 13, 2, 32768, -1, NULL }, { 13, 2, -32769, -1, NULL },
	{ 2, 4, 2147483647, 0, "FF FF FF 7F" }, { 2, 4, -2147483647 - 1, 0, "00 00 00 80" }, { 2, 4, -5, 0, "FB FF FF FF" },
	{ 2, 4, 2147483648, -1, NULL }, { 2, 4, -2147483649, -1, NULL },
	{ 4, 4, -4, 0, "FC FF FF FF" }, { 4, 4, 2147483648, -1, NULL }, { 4, 4, -2147483649, -1, NULL },
	{ 24, 8, -9, 0, "F7 FF FF FF FF FF FF FF" },
	{ 9, 4, -4, 1, NULL }, { 41, 4, -4, 1, NULL }, { 42, 4, -4, 1, NULL },
	{ 19, 4, -4, 1, NULL }, { 20, 4, -4, 1, NULL }, { 22, 4, -4, 1, NULL },
	{ 23, 4, 0, 1, NULL }, { 21, 4, 0, 1, NULL }, { 17, 8, 0, 1, NULL },
	{ 6, 8, 0, -1, NULL }, { 3, 4, 0, -1, NULL }, { 2, 8, 0, -1, NULL }, { 11, 8, 0, -1, NULL }
};

/*
 * The texts every one of which the assembler must refuse, each for the reason named in the comment above its group.
 */
static const char *const rejected_texts[] = {
	/* An unknown mnemonic or condition. */
	"foo %rax", "setfoo %al", "jfoo bar", "lockk addl $1, (%rax)",

	/* A repeat prefix on an instruction it means nothing to, and the MXCSR forms with a register. */
	"rep addq %rax, %rbx", "rep adcl %eax, %ebx", "rep mfence", "rep bswapl %eax", "rep popcntl %eax, %ecx", "rep lret", "stmxcsr %eax", "ldmxcsr %xmm0",

	/* A mnemonic without a size letter whose operands do not tell the size, or tell one it does not have. */
	"mov $1, (%rax)", "add $1, (%rax)", "inc (%rax)", "mov", "mov %rax, %xmm0", "mov $foo, %ax", "mov %eax, %rbx",
	"mov *%rax, %rbx", "push %eax", "push %ds", "push *%rax", "pop %cs", "pop $1", "in $5", "out %dx", "in %dx, %rax", "bswap %ax",
	"shld $5, %al, %bl", "cmove %al, %bl", "cmove %eax, (%rdx)",

	/* The count in %cl does not tell the size of the memory a shift or a rotate works on. */
	"shl %cl, (%rax)", "shr %cl, (%rax)", "sar %cl, (%rax)", "sal %cl, (%rax)", "rol %cl, (%rax)", "ror %cl, (%rax)",
	"rcl %cl, (%rax)", "rcr %cl, (%rax)",

	/* The operands the bit, count, far, frame and system instructions do not take, and conditions that do not exist. */
	"btb $1, %al", "cmovxl %eax, %ebx", "cmoveb %al, %bl", "lcall (%rax)", "lcall *%rax", "lcall $1, $2", "ljmp foo", "loop *foo",
	"loop %rcx", "loop foo@PLT", "jcxz foo", "enter $16", "enter $0x10000, $0", "enter $1, $256", "enter $foo, $0", "int3 $1",
	"lldt %eax", "lmsw %eax", "sgdt %rax", "cmpxchg8b %rax", "cmpxchg16b *(%rax)", "xsaves %rax", "pushl %fs", "rolq $256, %rax",
	"rolq %al, %rax", "shldl $5, %eax", "pushw $0xfffeffff", ".skip 200\nloop .-200",

	/* An operand of the wrong kind or size for every form of the mnemonic. */
	"movq %eax, %rbx", "movq $1, $2", "movq (%rax), (%rbx)", "movq %rax", "movq", "movb %rax, %al", "movl %ax, %eax",
	"movzbl %ax, %ecx", "movslq %rax, %rbx", "movss %rax, %xmm0", "cvtsi2sdq %xmm0, %xmm1",
	"movzx %eax, %rcx", "movzx %al, %cl", "movzx %ah, %rcx", "movzx (%rax), %ecx", "movsx (%rax), %rcx", "movzx %al",
	"movzx $1, %ecx", "movzx %al, (%rcx)", "movzx %ax, %cx", "movsx %ax, %cx", "movsx %eax, %ecx", "movsx (%rax), %ecx",
	"movsxd %eax, %ecx", "movsxd %ax, %rcx", "movzxb (%rax), %ecx",
	"addss %xmm0", "xorps $1, %xmm0", "setl %eax", "leaq %rax, %rbx", "leaq (%rax)", "pushq %eax", "pushq $0x80000000",
	"pushq $0xffffffff", "lgdt %rax", "ltr %eax", "movdqu %rax, %xmm0",
	"movdqu (%rdi), %ymm0", "vmovdqu %xmm0, %ymm1", "vmovdqu %ymm0, %rax", "movaps %ymm1, %xmm2", "lock vmovdqu %ymm0, (%rdi)",
	"vmovdqu (%ymm0), %ymm1", "addsd %ymm1, %xmm0", "movq %ymm0, %rax",
	"popq $1", "imulq $1, %rax, %rbx, %rcx", "movq %rax, %rbx, %rcx",

	/* A size letter the instruction does not have, or one that the operand contradicts. */
	"retl", "leavel", "iretb", "sysretw", "pushfl", "popfl", "cpuidq", "nopb %al", "movzl %ecx, %rbx", "faddt (%rax)",
	"fildt (%rax)", "lgdtw (%rax)", "seteq %al", "setew %ax", "setebb %al", "retq %rax", "retw $0x10000", "leaveq %rax",
	"cltq %rax", "pushw %ecx", "pushw $0x10000", "popw %rcx", "popw $1", "divb %cx", "idivb %ax", "idivw %cl", "imulb %cx",
	"leaw 8(%rcx), %ecx", "nopw %ecx", "movsb %cx, %ebx", "movsb %cl, %cl", "movsw %cl, %ebx", "movsw %cx, %bx",
	"movsl %ecx, %ebx", "movsl %cx, %rbx", "movzb %cx, %ebx", "movzw %cx, %cx", "seteb %ax", "ltrw %eax", "fadds %st(1)",
	"fildll %st(1)", "fnstsww %eax", "fxsaveq %rax", "callq %eax", "callq $5", "rep movsb %cl, %ebx", "lock pushw (%rax)",

	/* A string instruction with a destination outside %es, or with an address or a register it does not use. */
	"movsb (%rsi), %ds:(%rdi)", "stosb %al, %fs:(%rdi)", "scasb %gs:(%rdi), %al", "insb %dx, %ss:(%rdi)", "cmpsb %ds:(%rdi), (%rsi)",
	"movsb (%rdi), (%rsi)", "cmpsb (%rsi), (%rdi)", "movsb (%rax), (%rdi)", "stosb %al, (%rsi)", "movsb 8(%rsi), (%rdi)",
	"movsb foo(%rsi), (%rdi)", "lodsb (%rsi,%rax), %al", "movsb (%si), (%di)", "movsb (%esi), (%rdi)", "cmpsb (%rdi), (%esi)",
	"movsb *(%rsi), (%rdi)", "movsb foo, (%rdi)", "stosb %cl, (%rdi)", "stosb %ah, (%rdi)", "insb %cx, (%rdi)", "insb %edx, (%rdi)",
	"outsb (%rsi), (%rdx)", "outsb (%rsi), $5", "lodsb (%rsi), *%al", "lods %gs:(%esi), *%al", "stosb *%al, (%rdi)",
	"scasb (%rdi), *%al", "outsb (%rsi), *%dx", "insb *%dx, (%rdi)", "insb *(%dx), (%rdi)",

	/* A string instruction with a size its operands contradict, without a size, or with too few or too many operands. */
	"stosb %ax, (%rdi)", "lodsq (%rsi), %eax", "scasw (%rdi), %al", "movs (%rsi), (%rdi)", "cmps (%rdi), (%rsi)", "lods (%rsi)",
	"stos (%rdi)", "ins %dx, (%rdi)", "outs (%rsi), %dx", "lods", "insq %dx, (%rdi)", "outsq (%rsi), %dx", "movsb (%rsi)", "cmpsb (%rdi)",
	"insb (%rdi)", "outsb (%rsi)", "lodsb %al", "stosb (%rdi), %al, %al", "movsd (%rsi), (%rdi)", "lock movsb (%rsi), (%rdi)",
	"lock stosb %al, (%rdi)",

	/* The port in parentheses, which only a port instruction takes, and what cannot be a port. */
	"movw (%dx), %ax", "movw %cs:(%dx), %ax", "movb %al, (%dx)", "inb 8(%dx), %al", "inb %ds:(%dx), %al", "inb (%edx), %al", "inb (%cx), %al",
	"inb *%dx, %al", "inb *(%dx)", "outb *%al, %dx", "outb %al, *(%dx)",

	/* A register the encoder does not use, or one that does not exist. */
	"movq %rip, %rax", "movq %foo, %rax",
	"movq %xmm16, %xmm0", "movq %ymm16, %ymm0", "movw %ax, %cs", "movq %rax, %cs", "movw %ds, %es", "movw $1, %ds",
	"movb %al, %ds", "addw %ax, %ds",

	/* A memory operand that cannot be encoded. */
	"movl (%rax,%ecx), %eax", "movl (%eax,%rcx), %eax", "movl (%eax,%esp), %eax", "movl (%eip,%ecx), %eax", "movl %eip, %eax",
	"movl 0x80000000(%eax), %eax", "movl foo@PLT(%eax), %eax", "movl %es:%rax, %rbx",
	"movq (%rax,%rsp), %rbx", "movq (%rax,%rbx,3), %rcx", "movq (%rax,%ebx), %rcx",
	"movq (%rip,%rax), %rbx", "movq (%rax", "movq (%rax,", "movq (%rax,%rbx,2", "movq (%xmm0), %rax", "movq (%ax), %rax",
	"movq 0x100000000(%rax), %rbx", "movq 0x80000000, %rax", "movq 0x80000000(%rip), %rax",

	/* An immediate outside the range of the operand. */
	"addb $256, %al", "addb $-129, %al", "addq $0x80000000, %rax", "movl $0x100000000, %eax",
	"movw $65536, %ax", "shlq $256, %rax", "int $256", "addw $-32769, %ax", "imulq $0x80000000, %rax, %rbx",
	"movw $foo, %ax", "movb $foo, %al", "addb $foo, %al", "shlq $foo, %rax",

	/* A call or jump written with or without the star the wrong way, or a direct jump with the letter of the indirect one. */
	"jmpq foo", "jmpq foo@PLT", "jmpq 1f\n1:",
	"jmp %rax", "call %rax", "call *$5", "movq *%rax, %rbx", "jmp *foo, %rax", "call 8(%rax)",

	/* LOCK on an instruction that cannot be locked, or without a memory destination. */
	"lock cmpq %rax, (%rbx)", "lock movq %rax, (%rbx)", "lock addq %rax, %rbx", "lock addq (%rax), %rbx",
	"lock nop", "lock testq %rax, (%rbx)", "lock lock addl $1, (%rax)", "lock xaddl %eax, %ebx",
	"lock btl $1, (%rax)", "lock adcl %eax, %edx", "lock xchgl %eax, %ecx", "lock mull (%rax)", "lock shll (%rax)", "lock ret",

	/* A high byte register in an instruction that needs a REX prefix, or where a byte register is not taken or is another one. */
	"movb %ah, (%r8)", "movb %ah, %sil", "movb %spl, %bh", "movb %ah, %r8b", "movb (%rax,%r9), %ch", "movzbl %ah, %r8d",
	"movzbq %ah, %rax", "crc32b %ah, %rax", "rex64 movb %ah, %al", "movq %ah, %rax", "movw %ah, %ax", "movl (%ah), %eax", "shll %ch, %eax",
	"inb %dx, %ah", "outb %ah, %dx", "push %ah", "stosb %ah, (%rdi)", "movq %ah, %xmm0", "bswap %ah", "call *%ah",

	/* A prefix word written twice, after lock or a repeat prefix, or before what is not an instruction. */
	"data16 data16 nop", "addr32 addr32 nop", "rex64 rex64 nop", "cs cs nop", "cs ds", "fs gs movsb", "lock cs", "rep data16 nop", "lock lock",
	"rep rep movsb", "data16 5", "cs %eax", "data16 cs foo %eax", "data16 cs addr32 fs nop",

	/* A prefix word the instruction has already, or that would change the size of an immediate or an address. */
	"data16 movw %ax, %cx", "data16 movdqu (%rax), %xmm0", "data16 popcntl %eax, %ecx", "data16 vmovdqu (%rax), %ymm0",
	"data16 addl $1000, %ecx", "data16 movl $1, %eax", "data16 pushq $1000", "data16 call foo", "data16 jne foo",
	"rex64 movq %rax, %rcx", "rex64 movl $1, %eax", "rex64 vmovdqu (%rax), %ymm0", "rex64 addw $1000, (%rdi)",
	"rex64 add $1000, %ax", "rex64 movw $1, %ax", "rex64 movw $1, (%rdi)", "rex64 pushw $1000", "rex64 testw $1, %cx", "rex64 imulw $1000, %ax, %cx",
	"addr32 movsb (%rsi), (%rdi)", "addr32 stosb %al, (%rdi)", "addr32 jecxz .", "addr32 movl (%rax), %ecx",
	"addr32 movl foo, %ecx", "addr32 movl foo(%rip), %ecx", "cs movl %fs:(%rax), %ecx", "gs movsb %fs:(%rsi), (%rdi)",
	"cs data16 addr32 lock addq $0x12345678, 0x12345678(%r8d,%r9d,4)",

	/* The operands the bit counts, the checksum, the swapping moves, the prefetches and the selector instructions do not take. */
	"popcntb %al, %cl", "popcnt %al, %cl", "popcntl %ax, %ecx", "tzcntl %eax, (%rdx)", "lzcntq $1, %rax", "movbel %eax, %ecx", "movbeb %al, (%rcx)",
	"movbe $1, (%rcx)", "crc32 (%rax), %ecx", "crc32w %ax, %rcx", "crc32q %rax, %ecx", "crc32b %al, %cx", "crc32l %eax, (%rcx)",
	"prefetcht0 %rax", "prefetchnta $1", "prefetcht3 (%rax)", "clflushopt %rax", "endbr64 %rax", "rdtscp %eax", "lahf %ah", "xlat (%rcx)",
	"larw %eax, %cx", "larb %al, %cl", "larl $1, %ecx", "larl %ax, (%rdx)", "verr %al", "verw $1", "lock verw (%rax)", "lock popcntl (%rax), %ecx",

	/* An x87 form the encoder does not take. */
	"fadd %st(1)", "fadd %st, %st(1)", "faddp %st, %st(1)", "fadd (%rax)", "fld %st(8)", "fld %st(-1)",
	"fsub %st(1), %st(2)", "fchs %st(1)", "fld %st(", "fld %st(1", "fucomip %st, %st(1)", "fstp (%rax)", "flds %st(1)",
	"fstenv (%rax)", "fclex", "fnstenv %rax", "fldenv %rax", "fnclex (%rax)",

	/* A relocation modifier the operand does not allow, or one that does not exist. */
	"movq foo@PLT(%rip), %rax", "leaq foo@tpoff(%rip), %rax", "leaq foo@tlsgd(%rax), %rdi", "leaq foo@gottpoff(%rax), %rdi",
	"call foo@GOTPCREL", "jmp foo@tpoff", "movq $foo@PLT, %rax", "movq $foo@GOTPCREL, %rax", "movq foo@tlsdesc(%rip), %rax",
	"movq foo@bar(%rip), %rax", "movq foo@dtpoff(%rip), %rax", "leaq foo@GOTPCREL(%rax), %rbx", "call foo@tlsgd",

	/* The control registers where they do not belong, a control register that is not accepted, and the size mismatches of inc and dec. */
	"movq %cr0, %eax", "movl %cr0, %eax", "movq %cr1, %rax", "movq %cr5, %rax", "movq %cr0, %cr3", "movq %cr0, (%rax)", "movq $1, %cr0",
	"movq (%cr3), %rax", "movq %rax, %cr9", "movq %rax, %cr", "incq %eax", "incl %rax", "incb %ax", "incw %eax", "decq %al", "decl %ax",
	"incq", "incq %rax, %rbx", "cli %rax", "hlt $1", "sfence %rax", "lock incl %eax", "lock decq %rax", "lock cli", "dec (%rax)",
	"mov %cr0, %eax", "mov %eax, %cr0", "mov %cr1, %rax", "mov $1, %cr0",

	/* The port, accumulator and debug register forms that do not exist, and the memory forms written with a register. */
	"inb %dx, %ax", "inb %cx, %al", "inb %dx, %bl", "inw $256, %ax", "outb %bl, %dx", "outl %eax, %edx", "rep inb %dx, %al",
	"rdrand (%rax)", "rdrand $1", "movq %dr0, %eax", "movl %dr0, %eax", "movq %dr8, %rax", "movq (%dr0), %rax",
	"movq %dr0, (%rax)", "movq %dr0, %cr0", "fnstsw %eax", "fnstsw %bx", "invlpg %rax", "clflush %rax", "xsave64 %rax",
	"lock invlpg (%rax)", "wbinvd %rax",

	/* In 16-bit and 32-bit code: a modifier, a reference to the GOT, a 64-bit register, and a mode the i386 encoder does not have. */
	".code16\ncall foo@PLT", ".code32\nmovl $foo@tpoff, %eax", ".code32\nleal _GLOBAL_OFFSET_TABLE_, %eax", ".code16\nmovq %rax, %rbx",
	".code32\npushq %rax",

	/* The Intel syntax is not read, and AT&T takes no other word than prefix. */
	".intel_syntax\nnop", ".intel_syntax noprefix\nnop", ".att_syntax noprefix\nnop",

	/* Leftovers on the line, or a missing operand after a comma. */
	"movq %rax, ", "movq %rax,, %rbx", "ret %rax", "nop 1", "syscall $1", "movq $, %rax", "movq %, %rax"
};

/* The size of the line the diagnostics of a failed check are formatted into. */
#define MESSAGE_SIZE	1024

/* The line a failed check names, kept apart so the text it quotes can be long. */
static char check_message[MESSAGE_SIZE];

static void open_diagnostic_stream(void);
static int assemble_text(const char *text, struct zc_obj *obj, struct zc_diag *diag);
static size_t parse_hex(const char *hex, unsigned char *out, size_t capacity);
static const struct zc_obj_section *text_section(const struct zc_obj *obj);
static void format_bytes(const unsigned char *bytes, size_t length, char *out, size_t capacity);
static void check_bytes(const char *text, const unsigned char *actual, size_t actual_length, const unsigned char *expected, size_t expected_length);
static void check_relocations(const char *text, const struct zc_obj *obj, unsigned expected_count, const struct x64_expected_reloc *expected);
static void check_expected_text(const char *text, const unsigned char *expected, size_t expected_length);
static void check_vector(const struct x64_vector *vector);
static void check_reloc_vector(const struct x64_reloc_vector *vector);
static void check_rejected(const char *text);
static void run_vectors(const struct x64_vector *vectors, unsigned count);
static void run_reloc_vectors(const struct x64_reloc_vector *vectors, unsigned count);
static void check_register_grid(const char *mnemonic, const char *const *names, int operand_size_prefix, int wide, unsigned opcode, int byte_registers);
static unsigned build_memory_bytes(unsigned char *out, int base, int index, unsigned scale, long displacement);
static void check_memory_operand(int base, int index, unsigned scale, long displacement, int explicit_zero);
static int name_is_first_word(const char *text, const char *name);
static int name_has_vector(const char *name);
static void check_mnemonic_has_vector(const char *name);
static int is_forced_rex_register(unsigned number);

/*
 * Opens the scratch file the assembler's messages are written to, once.
 */
static void
open_diagnostic_stream(void)
{
	/* The file is made on first use and kept for every later assembly. */
	if (diagnostic_stream == NULL)
		diagnostic_stream = tmpfile();

	/* Falls back to the null sink when the host's temporary directory is not writable. */
	if (diagnostic_stream == NULL)
		diagnostic_stream = fopen("/dev/null", "w");

	/* The tests cannot run without somewhere to put the messages. */
	if (diagnostic_stream == NULL)
		zc_internal_error(__FILE__, __LINE__, "cannot open a scratch file");
}

/*
 * Assembles a text with the x86_64 operation table: 0, or -1 when the assembler reported an error.
 */
static int
assemble_text(
	const char *text,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	int status;

	/* Starts a fresh diagnostic sink and an empty object for the text. */
	open_diagnostic_stream();
	zc_diag_init(diag, "test_x64_enc", diagnostic_stream);
	zc_obj_init(obj, &zc_target_x86_64);

	/* Assembles the text. */
	status = as_assemble_ops("test.s", text, strlen(text), &zc_target_x86_64, &x64_as_target_ops, obj, diag);

	/* Reports whether the assembly succeeded. */
	return status;
}

/*
 * Reads hex bytes separated by spaces into out: the number of bytes.
 */
static size_t
parse_hex(
	const char *hex,
	unsigned char *out,
	size_t capacity)
{
	size_t count;
	unsigned value;
	unsigned digit;
	int in_byte;

	/* Takes two hex digits at a time and skips the spaces between. */
	count = 0;
	value = 0;
	in_byte = 0;
	while (*hex != '\0') {
		if (*hex == ' ') {
			if (in_byte) {
				if (count >= capacity)
					zc_internal_error(__FILE__, __LINE__, "expected bytes too long");
				out[count] = (unsigned char)value;
				count++;
				value = 0;
				in_byte = 0;
			}
			hex++;
			continue;
		}
		digit = 0;
		if (*hex >= '0' && *hex <= '9')
			digit = (unsigned)(*hex - '0');
		else if (*hex >= 'A' && *hex <= 'F')
			digit = (unsigned)(*hex - 'A' + 10);
		else if (*hex >= 'a' && *hex <= 'f')
			digit = (unsigned)(*hex - 'a' + 10);
		value = (value << 4) | digit;
		in_byte = 1;
		hex++;
	}

	/* A last byte without a space after it. */
	if (in_byte) {
		if (count >= capacity)
			zc_internal_error(__FILE__, __LINE__, "expected bytes too long");
		out[count] = (unsigned char)value;
		count++;
	}

	/* Reports how many bytes were read. */
	return count;
}

/*
 * Returns the .text section of an object.
 */
static const struct zc_obj_section *
text_section(
	const struct zc_obj *obj)
{
	uint32_t index;

	/* The assembler always creates .text. */
	index = zc_obj_find_section(obj, ".text");

	/* The section itself. */
	return zc_obj_section_at(obj, index);
}

/*
 * Writes bytes as hex pairs into out, cut short when out is small.
 */
static void
format_bytes(
	const unsigned char *bytes,
	size_t length,
	char *out,
	size_t capacity)
{
	size_t index;
	size_t used;

	/* Each byte takes three characters: two digits and a space. */
	used = 0;
	out[0] = '\0';
	for (index = 0;
	     index < length;
	     index++) {
		if (used + 4 > capacity)
			break;
		sprintf(out + used, "%02X ", (unsigned)bytes[index]);
		used += 3;
	}
}

/*
 * Checks that assembled bytes are the expected bytes, naming the text when they are not.
 */
static void
check_bytes(
	const char *text,
	const unsigned char *actual,
	size_t actual_length,
	const unsigned char *expected,
	size_t expected_length)
{
	char actual_hex[200];
	char expected_hex[200];
	int different;

	/* A check is counted whether or not it passes. */
	check_count++;

	/* The same length and the same bytes pass. */
	different = 1;
	if (actual_length == expected_length) {
		different = memcmp(actual, expected, expected_length);
		if (different == 0)
			return;
	}

	/* Names the text with both byte strings. */
	format_bytes(actual, actual_length, actual_hex, sizeof(actual_hex));
	format_bytes(expected, expected_length, expected_hex, sizeof(expected_hex));
	sprintf(check_message, "[%.300s] assembled to {%s} expected {%s}", text, actual_hex, expected_hex);
	check_fail(__FILE__, __LINE__, check_message);
}

/*
 * Checks the relocations of .text against the expected ones.
 */
static void
check_relocations(
	const char *text,
	const struct zc_obj *obj,
	unsigned expected_count,
	const struct x64_expected_reloc *expected)
{
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	unsigned index;
	int different;

	/* A check of the count. */
	section = text_section(obj);
	check_count++;
	if (section->relocs.count != expected_count) {
		sprintf(check_message, "[%.300s] left %lu relocations, expected %u", text, (unsigned long)section->relocs.count, expected_count);
		check_fail(__FILE__, __LINE__, check_message);
		return;
	}

	/* Compares each relocation in the order the fixups were written. */
	for (index = 0;
	     index < expected_count;
	     index++) {
		reloc = zc_vec_at(&section->relocs, index);
		check_count++;
		if (reloc->type != expected[index].type || reloc->offset != expected[index].offset || reloc->addend != expected[index].addend) {
			sprintf(check_message, "[%.300s] relocation %u is type %u at %lu addend %ld, expected type %u at %lu addend %ld", text, index,
				(unsigned)reloc->type, (unsigned long)reloc->offset, (long)reloc->addend,
				(unsigned)expected[index].type, (unsigned long)expected[index].offset, (long)expected[index].addend);
			check_fail(__FILE__, __LINE__, check_message);
			continue;
		}
		if (expected[index].symbol == NULL)
			continue;
		symbol = zc_obj_symbol_at(obj, reloc->symbol);
		check_count++;
		different = strcmp(symbol->name, expected[index].symbol);
		if (different != 0) {
			sprintf(check_message, "[%.300s] relocation %u is against '%s', expected '%s'", text, index, symbol->name, expected[index].symbol);
			check_fail(__FILE__, __LINE__, check_message);
		}
	}
}

/*
 * Assembles a text that must succeed and checks its bytes, with no relocation.
 */
static void
check_expected_text(
	const char *text,
	const unsigned char *expected,
	size_t expected_length)
{
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	int status;

	/* The text must assemble without an error. */
	status = assemble_text(text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		sprintf(check_message, "[%.300s] did not assemble", text);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}

	/* Compares the bytes and expects no relocation. */
	section = text_section(&obj);
	check_bytes(text, section->data.data, section->data.length, expected, expected_length);
	check_relocations(text, &obj, 0, NULL);
	zc_obj_free(&obj);
}

/*
 * Checks one vector: the text assembles to the bytes and leaves no relocation.
 */
static void
check_vector(
	const struct x64_vector *vector)
{
	unsigned char expected[BYTES_SIZE];
	size_t expected_length;

	/* Reads the expected bytes and checks the assembly. */
	expected_length = parse_hex(vector->bytes, expected, sizeof(expected));
	check_expected_text(vector->text, expected, expected_length);
}

/*
 * Checks one vector with relocations: the bytes and each relocation.
 */
static void
check_reloc_vector(
	const struct x64_reloc_vector *vector)
{
	unsigned char expected[BYTES_SIZE];
	size_t expected_length;
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	int status;

	/* The text must assemble without an error. */
	expected_length = parse_hex(vector->bytes, expected, sizeof(expected));
	status = assemble_text(vector->text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		sprintf(check_message, "[%.300s] did not assemble", vector->text);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}

	/* Compares the bytes and the relocations. */
	section = text_section(&obj);
	check_bytes(vector->text, section->data.data, section->data.length, expected, expected_length);
	check_relocations(vector->text, &obj, vector->reloc_count, vector->relocs);
	zc_obj_free(&obj);
}

/*
 * Checks that a text is refused with at least one error.
 */
static void
check_rejected(
	const char *text)
{
	struct zc_obj obj;
	struct zc_diag diag;
	int status;

	/* Assembles the text, which must fail and say so. */
	status = assemble_text(text, &obj, &diag);
	check_count++;
	if (status == 0 || diag.error_count == 0) {
		sprintf(check_message, "[%.300s] was accepted", text);
		check_fail(__FILE__, __LINE__, check_message);
	}
	zc_obj_free(&obj);
}

/*
 * Checks every vector of a table.
 */
static void
run_vectors(
	const struct x64_vector *vectors,
	unsigned count)
{
	unsigned index;

	/* One check per vector. */
	for (index = 0;
	     index < count;
	     index++)
		check_vector(&vectors[index]);
}

/*
 * Checks every vector with relocations of a table.
 */
static void
run_reloc_vectors(
	const struct x64_reloc_vector *vectors,
	unsigned count)
{
	unsigned index;

	/* One check per vector. */
	for (index = 0;
	     index < count;
	     index++)
		check_reloc_vector(&vectors[index]);
}

/*
 * Tells whether the byte register of this hardware number (4 to 7) needs a REX prefix to be named.
 */
static int
is_forced_rex_register(
	unsigned number)
{
	/* spl, bpl, sil and dil share the numbers 4 to 7 with ah, ch, dh and bh, which only an absent REX names. */
	if (number >= 4 && number <= 7)
		return 1;

	/* The other byte registers need no REX of their own. */
	return 0;
}

/*
 * Checks a register-to-register move of every pair of the sixteen registers of one size.
 *
 * Values referenced: [SDM2] Vol.2 2.2.1, Table 2-4: REX is 0100WRXB, R extends the ModRM reg
 * field and B the rm field; 2.1.3, Figure 2-1: ModRM is mod(2) reg(3) rm(3), mod 11 for a register.
 */
static void
check_register_grid(
	const char *mnemonic,
	const char *const *names,
	int operand_size_prefix,
	int wide,
	unsigned opcode,
	int byte_registers)
{
	unsigned char expected[8];
	char text[TEXT_SIZE];
	unsigned source;
	unsigned destination;
	unsigned length;
	unsigned rex;
	int forced;

	/* Every source with every destination. */
	for (source = 0;
	     source < 16;
	     source++) {
		for (destination = 0;
		     destination < 16;
		     destination++) {
			sprintf(text, "%s %%%s, %%%s", mnemonic, names[source], names[destination]);
			length = 0;
			if (operand_size_prefix) {
				expected[length] = 0x66;
				length++;
			}

			/* The REX bits: W for a 64-bit move, R for the high source, B for the high destination. */
			rex = 0;
			if (wide)
				rex |= 8;
			if (source >= 8)
				rex |= 4;
			if (destination >= 8)
				rex |= 1;

			/* Byte registers spl to dil need a REX even with no bit set. */
			forced = 0;
			if (byte_registers) {
				if (is_forced_rex_register(source) || is_forced_rex_register(destination))
					forced = 1;
			}
			if (rex != 0 || forced) {
				expected[length] = (unsigned char)(0x40 | rex);
				length++;
			}
			expected[length] = (unsigned char)opcode;
			length++;
			expected[length] = (unsigned char)(0xC0 | ((source & 7) << 3) | (destination & 7));
			length++;
			check_expected_text(text, expected, length);
		}
	}
}

/*
 * Builds the bytes of "movq disp(%base,%index,scale), %rcx" from the ModRM and SIB tables.
 *
 * Values referenced: [SDM2] Vol.2 2.1.5, Tables 2-2 and 2-3: rm 100 announces a SIB byte
 * (it is needed for a base whose low bits are 100, and for any index); mod 00 with rm 101 or
 * SIB base 101 means no base, so a base whose low bits are 101 needs a displacement; a disp8
 * is signed.  index and base are register numbers, or -1 for none.
 */
static unsigned
build_memory_bytes(
	unsigned char *out,
	int base,
	int index,
	unsigned scale,
	long displacement)
{
	unsigned length;
	unsigned rex;
	unsigned scale_bits;
	unsigned modrm_mod;
	unsigned modrm_rm;
	unsigned base_low;
	int needs_sib;
	unsigned long wide;

	/* REX.W for the 64-bit load, X for a high index and B for a high base. */
	rex = 0x48;
	if (index >= 8)
		rex |= 2;
	if (base >= 8)
		rex |= 1;
	out[0] = (unsigned char)rex;
	out[1] = 0x8B;
	length = 2;

	/* The scale bits of the SIB byte. */
	scale_bits = 0;
	if (scale == 2)
		scale_bits = 1;
	if (scale == 4)
		scale_bits = 2;
	if (scale == 8)
		scale_bits = 3;

	/* No base: mod 00, rm 100, a SIB byte with base 101 and a 32-bit displacement. */
	if (base < 0) {
		out[length] = 0x0C;
		length++;
		out[length] = (unsigned char)((scale_bits << 6) | (((unsigned)index & 7) << 3) | 5);
		length++;
		wide = (unsigned long)displacement & 0xFFFFFFFFUL;
		out[length] = (unsigned char)(wide & 0xFF);
		out[length + 1] = (unsigned char)((wide >> 8) & 0xFF);
		out[length + 2] = (unsigned char)((wide >> 16) & 0xFF);
		out[length + 3] = (unsigned char)((wide >> 24) & 0xFF);
		return length + 4;
	}

	/* A SIB byte is needed for an index and for a base of rsp or r12. */
	base_low = (unsigned)base & 7;
	needs_sib = 0;
	if (index >= 0)
		needs_sib = 1;
	if (base_low == 4)
		needs_sib = 1;

	/* The displacement: none for 0 (except with a base of rbp or r13), 8 bits when it fits, else 32. */
	if (displacement == 0 && base_low != 5)
		modrm_mod = 0;
	else if (displacement >= -128 && displacement <= 127)
		modrm_mod = 1;
	else
		modrm_mod = 2;
	modrm_rm = base_low;
	if (needs_sib)
		modrm_rm = 4;

	/* The ModRM byte has the register rcx (1) in its reg field. */
	out[length] = (unsigned char)((modrm_mod << 6) | (1 << 3) | modrm_rm);
	length++;
	if (needs_sib) {
		if (index >= 0)
			out[length] = (unsigned char)((scale_bits << 6) | (((unsigned)index & 7) << 3) | base_low);
		else
			out[length] = (unsigned char)((scale_bits << 6) | (4 << 3) | base_low);
		length++;
	}
	if (modrm_mod == 1) {
		out[length] = (unsigned char)(displacement & 0xFF);
		length++;
	}
	if (modrm_mod == 2) {
		wide = (unsigned long)displacement & 0xFFFFFFFFUL;
		out[length] = (unsigned char)(wide & 0xFF);
		out[length + 1] = (unsigned char)((wide >> 8) & 0xFF);
		out[length + 2] = (unsigned char)((wide >> 16) & 0xFF);
		out[length + 3] = (unsigned char)((wide >> 24) & 0xFF);
		length += 4;
	}

	/* The bytes of the whole instruction. */
	return length;
}

/*
 * Assembles one memory operand and checks it against the bytes the tables give.
 */
static void
check_memory_operand(
	int base,
	int index,
	unsigned scale,
	long displacement,
	int explicit_zero)
{
	unsigned char expected[16];
	char text[TEXT_SIZE];
	char displacement_text[32];
	unsigned length;

	/* Writes the displacement, leaving it out for 0 unless asked to write it. */
	displacement_text[0] = '\0';
	if (displacement != 0 || explicit_zero)
		sprintf(displacement_text, "%ld", displacement);

	/* Writes the operand with or without an index and a base. */
	if (base >= 0 && index >= 0)
		sprintf(text, "movq %s(%%%s,%%%s,%u), %%rcx", displacement_text, names64[base], names64[index], scale);
	else if (base >= 0)
		sprintf(text, "movq %s(%%%s), %%rcx", displacement_text, names64[base]);
	else
		sprintf(text, "movq %s(,%%%s,%u), %%rcx", displacement_text, names64[index], scale);

	/* Compares with the bytes of the tables. */
	length = build_memory_bytes(expected, base, index, scale, displacement);
	check_expected_text(text, expected, length);
}

/*
 * Tells whether the first word of a text (after a LOCK or the label "1:") is the name, with the text running on after it.
 */
static int
name_is_first_word(
	const char *text,
	const char *name)
{
	size_t length;
	int different;

	/* Skips a LOCK in front of the instruction. */
	different = strncmp(text, "lock ", 5);
	if (different == 0)
		text += 5;

	/* Skips the label a branch goes back to. */
	different = strncmp(text, "1: ", 3);
	if (different == 0)
		text += 3;

	/* The name must match and be followed by a space or the end of a line. */
	length = strlen(name);
	different = strncmp(text, name, length);
	if (different != 0)
		return 0;
	if (text[length] == ' ' || text[length] == '\0' || text[length] == '\n')
		return 1;

	/* The text starts with a longer word. */
	return 0;
}

/*
 * Every table of vectors that assembles without a relocation, for the check that each mnemonic has an example.
 */
static const struct {
	const struct x64_vector *vectors;
	unsigned count;
} vector_tables[] = {
	{ crt_vectors, ZC_COUNTOF(crt_vectors) },
	{ rex_vectors, ZC_COUNTOF(rex_vectors) },
	{ modrm_memory_vectors, ZC_COUNTOF(modrm_memory_vectors) },
	{ immediate_vectors, ZC_COUNTOF(immediate_vectors) },
	{ alu_vectors, ZC_COUNTOF(alu_vectors) },
	{ shift_vectors, ZC_COUNTOF(shift_vectors) },
	{ movsx_vectors, ZC_COUNTOF(movsx_vectors) },
	{ branch_vectors, ZC_COUNTOF(branch_vectors) },
	{ setcc_vectors, ZC_COUNTOF(setcc_vectors) },
	{ sse_vectors, ZC_COUNTOF(sse_vectors) },
	{ x87_vectors, ZC_COUNTOF(x87_vectors) },
	{ atomic_vectors, ZC_COUNTOF(atomic_vectors) },
	{ suffix_vectors, ZC_COUNTOF(suffix_vectors) },
	{ string_vectors, ZC_COUNTOF(string_vectors) },
	{ system_vectors, ZC_COUNTOF(system_vectors) },
	{ carry_vectors, ZC_COUNTOF(carry_vectors) },
	{ rotate_vectors, ZC_COUNTOF(rotate_vectors) },
	{ bit_vectors, ZC_COUNTOF(bit_vectors) },
	{ control_vectors, ZC_COUNTOF(control_vectors) },
	{ transfer_vectors, ZC_COUNTOF(transfer_vectors) },
	{ bare_vectors, ZC_COUNTOF(bare_vectors) },
	{ address_vectors, ZC_COUNTOF(address_vectors) },
	{ lock_vectors, ZC_COUNTOF(lock_vectors) },
	{ high_byte_vectors, ZC_COUNTOF(high_byte_vectors) },
	{ extension_vectors, ZC_COUNTOF(extension_vectors) },
	{ prefix_vectors, ZC_COUNTOF(prefix_vectors) }
};

/*
 * Every table of vectors that leaves relocations, for the same check.
 */
static const struct {
	const struct x64_reloc_vector *vectors;
	unsigned count;
} reloc_tables[] = {
	{ reloc_vectors, ZC_COUNTOF(reloc_vectors) },
	{ tls_vectors, ZC_COUNTOF(tls_vectors) },
	{ program_vectors, ZC_COUNTOF(program_vectors) },
	{ other_reloc_vectors, ZC_COUNTOF(other_reloc_vectors) }
};

/*
 * The mnemonics that stand alone, without a size letter, written in the instruction set of the encoder.
 *
 * Values referenced: the list of instructions of the encoder in the design of the assembler (the
 * transfer, control, special, SSE, x87 and atomic groups); the sized arithmetic mnemonics are
 * built from stems and size letters below.
 */
static const char *const plain_mnemonics[] = {
	"movb", "movw", "movl", "movq", "movabsq", "movabs", "movsbw", "movsbl", "movsbq", "movswl", "movswq", "movslq",
	"movzbw", "movzbl", "movzbq", "movzwl", "movzwq", "movzx", "movsx", "movsxd", "leaq", "leal", "pushq", "popq",
	"cltd", "cqto", "jmp", "call", "ret", "syscall", "int", "ud2", "pause", "nop", "mfence", "cpuid", "rdtsc", "xgetbv",
	"cli", "sti", "hlt", "sfence", "lfence", "swapgs", "iretq", "sysretq", "lretq", "pushfq", "popfq", "rdmsr", "wrmsr",
	"lgdt", "lidt", "ltr", "movdqu", "vmovdqu",
	"wbinvd", "fninit", "fnstsw", "fxsave", "fxrstor", "fxsave64", "fxrstor64", "xsave", "xrstor", "xsaveopt",
	"xsave64", "xrstor64", "xsaveopt64", "xsetbv", "rdrand", "rdrandw", "rdrandl", "rdrandq",
	"inb", "inw", "inl", "outb", "outw", "outl", "insb", "insw", "insl", "outsb", "outsw", "outsl",
	"invlpg", "clflush", "monitor", "mwait",
	"movss", "movsd", "movaps", "movups", "movupd", "movapd", "movdqa", "movd", "andps", "andpd", "andnps", "andnpd",
	"orps", "orpd", "xorpd", "addss", "addsd", "subss", "subsd", "mulss", "mulsd", "divss", "divsd",
	"ucomiss", "ucomisd", "xorps", "cvtsi2ssl", "cvtsi2ssq", "cvtsi2sdl", "cvtsi2sdq",
	"cvttss2sil", "cvttss2siq", "cvttsd2sil", "cvttsd2siq", "cvtss2sd", "cvtsd2ss",
	"flds", "fldl", "fldt", "fstps", "fstpl", "fstpt", "fildl", "fildq", "fistpl", "fistpq",
	"fadd", "fsub", "fmul", "fdiv", "fchs", "fucomip", "fstp", "fnstcw", "fldcw", "fnstenv", "fldenv", "fnclex", "fld",
	"idivb", "idivw", "idivl", "idivq", "divb", "divw", "divl", "divq", "imulb", "imulw", "imull", "imulq",
	"retq", "retw", "leave", "leaveq", "callq", "jmpq", "iret", "iretl", "iretw", "lret", "lretl", "lretw", "sysret", "sysretl",
	"pushf", "popf", "pushfw", "popfw", "pushw", "popw", "leaw", "nopw", "nopl", "nopq", "cbtw", "cwtl", "cltq", "cwtd",
	"movsb", "movsw", "movsl", "movzb", "movzw", "ltrw", "lgdtq", "lidtq", "fxsaveq", "fxrstorq", "xsaveq", "xrstorq", "xsaveoptq",
	"filds", "fildll", "fistps", "fistpll", "fldcww", "fnstcww", "fnstsww",
	"fadds", "faddl", "fsubs", "fsubl", "fmuls", "fmull", "fdivs", "fdivl",
	"btw", "btl", "btq", "btsw", "btsl", "btsq", "btrw", "btrl", "btrq", "btcw", "btcl", "btcq", "bsfw", "bsfl", "bsfq",
	"bsrw", "bsrl", "bsrq", "shldw", "shldl", "shldq", "shrdw", "shrdl", "shrdq", "bswapl", "bswapq", "loop", "loope",
	"loopz", "loopne", "loopnz", "jrcxz", "jecxz", "lcall", "lcallw", "lcalll", "lcallq", "ljmp", "ljmpw", "ljmpl", "ljmpq",
	"enter", "int3", "clc", "stc", "cmc", "cbw", "cwde", "cdqe", "cwd", "cdq", "cqo", "sgdt", "sgdtq", "sidt", "sidtq",
	"lldt", "lldtw", "lmsw", "lmsww", "sldtw", "sldtl", "sldtq", "strw", "strl", "strq", "smsww", "smswl", "smswq", "clts",
	"sysenter", "sysexit", "sysexitl", "sysexitq", "xrstors", "xrstors64", "xsavec", "xsavec64", "xsaves", "xsaves64",
	"cmpxchg8b", "cmpxchg16b", "salb", "sall", "salq", "sal", "mov", "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp",
	"test", "neg", "not", "mul", "imul", "div", "idiv", "inc", "dec", "lea", "xchg", "xadd", "cmpxchg", "bt", "bts", "btr",
	"btc", "bsf", "bsr", "bswap", "push", "pop", "sldt", "str", "smsw", "shl", "shr", "sar", "rol", "ror", "rcl", "rcr",
	"shld", "shrd", "in", "out", "popcntw", "popcntl", "popcntq", "popcnt", "tzcntw", "tzcntl", "tzcntq", "tzcnt", "lzcntw", "lzcntl", "lzcntq",
	"lzcnt", "prefetchnta", "prefetcht0", "prefetcht1", "prefetcht2", "prefetch", "prefetchw", "prefetchwt1", "clflushopt", "crc32b", "crc32w",
	"crc32l", "crc32q", "crc32", "movbew", "movbel", "movbeq", "movbe", "endbr64", "endbr32", "rdtscp", "lahf", "sahf", "xlat", "xlatb", "emms",
	"invd", "fwait", "wait", "larw", "larl", "larq", "lar", "lslw", "lsll", "lslq", "lsl", "verr", "verrw", "verw"
};

/*
 * The stems of the mnemonics that exist in the four sizes b, w, l and q.
 */
static const char *const sized_stems[] = {
	"add", "sub", "and", "or", "xor", "cmp", "test", "neg", "not", "shl", "shr", "sar", "xchg", "xadd", "cmpxchg", "inc", "dec",
	"adc", "sbb", "mul", "rol", "ror", "rcl", "rcr"
};

/*
 * Tells whether some vector of any table has the name as its mnemonic.
 */
static int
name_has_vector(
	const char *name)
{
	unsigned table;
	unsigned index;
	int found;

	/* Looks through the vectors that leave no relocation. */
	for (table = 0;
	     table < ZC_COUNTOF(vector_tables);
	     table++) {
		for (index = 0;
		     index < vector_tables[table].count;
		     index++) {
			found = name_is_first_word(vector_tables[table].vectors[index].text, name);
			if (found)
				return 1;
		}
	}

	/* Looks through the vectors that leave relocations. */
	for (table = 0;
	     table < ZC_COUNTOF(reloc_tables);
	     table++) {
		for (index = 0;
		     index < reloc_tables[table].count;
		     index++) {
			found = name_is_first_word(reloc_tables[table].vectors[index].text, name);
			if (found)
				return 1;
		}
	}

	/* No vector uses the name. */
	return 0;
}

/*
 * Checks that a mnemonic has at least one vector.
 */
static void
check_mnemonic_has_vector(
	const char *name)
{
	int found;

	/* A check per mnemonic. */
	found = name_has_vector(name);
	check_count++;
	if (!found) {
		sprintf(check_message, "mnemonic %s has no vector", name);
		check_fail(__FILE__, __LINE__, check_message);
	}
}

/* Checks the instructions of the C runtime start files and the other instructions they use, and the programs they make. */
static void
test_enc_crt_instructions(void)
{
	/* The instruction forms, then whole programs with labels. */
	run_vectors(crt_vectors, ZC_COUNTOF(crt_vectors));
	run_reloc_vectors(program_vectors, ZC_COUNTOF(program_vectors));
}

/* Checks each bit of the REX prefix and the byte registers that need an empty one. */
static void
test_enc_rex_bits(void)
{
	unsigned char expected[4];
	unsigned rex_bit;
	char text[TEXT_SIZE];

	/* The worked vectors. */
	run_vectors(rex_vectors, ZC_COUNTOF(rex_vectors));

	/* The W bit by operand size: set for 64 bits only, with no prefix at all for the low 32-bit registers. */
	check_expected_text("movq %rax, %rax", (const unsigned char *)"\x48\x89\xC0", 3);
	check_expected_text("movl %eax, %eax", (const unsigned char *)"\x89\xC0", 2);

	/* The bits R and B for each of the eight high registers by their number. */
	for (rex_bit = 8;
	     rex_bit < 16;
	     rex_bit++) {
		sprintf(text, "movq %%%s, %%rax", names64[rex_bit]);
		expected[0] = 0x4C;
		expected[1] = 0x89;
		expected[2] = (unsigned char)(0xC0 | ((rex_bit & 7) << 3));
		check_expected_text(text, expected, 3);
		sprintf(text, "movq %%rax, %%%s", names64[rex_bit]);
		expected[0] = 0x49;
		expected[1] = 0x89;
		expected[2] = (unsigned char)(0xC0 | (rex_bit & 7));
		check_expected_text(text, expected, 3);
	}
}

/* Checks the second spellings with a size letter and the sizes they add, and the letter b after every condition of set. */
static void
test_enc_size_letters(void)
{
	unsigned char expected[3];
	unsigned index;
	char text[TEXT_SIZE];

	/* The worked vectors. */
	run_vectors(suffix_vectors, ZC_COUNTOF(suffix_vectors));

	/* Every condition name of set may be followed by b: SETcc = 0F 90+cc /0. */
	expected[0] = 0x0F;
	expected[2] = 0xC1;
	for (index = 0;
	     index < ZC_COUNTOF(condition_cases);
	     index++) {
		sprintf(text, "set%sb %%cl", condition_cases[index].name);
		expected[1] = (unsigned char)(0x90 + condition_cases[index].code);
		check_expected_text(text, expected, 3);
	}
}

/* Checks the operands written with the string instructions. */
static void
test_enc_string_operands(void)
{
	/* The worked vectors. */
	run_vectors(string_vectors, ZC_COUNTOF(string_vectors));
}

/* Checks the instructions and the forms that hand-written assembly uses and the compiler does not write. */
static void
test_enc_handwritten(void)
{
	static const char sizes[] = "wlq";
	static const char *const registers[] = { "%ax, %dx", "%eax, %edx", "%rax, %rdx" };
	unsigned char expected[5];
	unsigned index;
	unsigned size;
	unsigned length;
	char text[TEXT_SIZE];

	/* The worked vectors, and the relocations of the same instructions. */
	run_vectors(carry_vectors, ZC_COUNTOF(carry_vectors));
	run_vectors(rotate_vectors, ZC_COUNTOF(rotate_vectors));
	run_vectors(bit_vectors, ZC_COUNTOF(bit_vectors));
	run_vectors(control_vectors, ZC_COUNTOF(control_vectors));
	run_vectors(transfer_vectors, ZC_COUNTOF(transfer_vectors));
	run_vectors(bare_vectors, ZC_COUNTOF(bare_vectors));
	run_vectors(address_vectors, ZC_COUNTOF(address_vectors));
	run_vectors(lock_vectors, ZC_COUNTOF(lock_vectors));
	run_vectors(high_byte_vectors, ZC_COUNTOF(high_byte_vectors));
	run_vectors(extension_vectors, ZC_COUNTOF(extension_vectors));
	run_vectors(prefix_vectors, ZC_COUNTOF(prefix_vectors));
	run_reloc_vectors(other_reloc_vectors, ZC_COUNTOF(other_reloc_vectors));

	/* Every condition name of cmov, with each size letter and without: CMOVcc = 0F 40+cc /r, reg = rdx, rm = rax. */
	for (index = 0;
	     index < ZC_COUNTOF(condition_cases);
	     index++) {
		for (size = 0;
		     size < 3;
		     size++) {
			/* The prefix of the size, then the opcode and the registers. */
			length = 0;
			if (size == 0)
				expected[length++] = 0x66;
			if (size == 2)
				expected[length++] = 0x48;
			expected[length++] = 0x0F;
			expected[length++] = (unsigned char)(0x40 + condition_cases[index].code);
			expected[length++] = 0xD0;

			/* The same bytes with the letter and without it. */
			sprintf(text, "cmov%s%c %s", condition_cases[index].name, sizes[size], registers[size]);
			check_expected_text(text, expected, length);
			sprintf(text, "cmov%s %s", condition_cases[index].name, registers[size]);
			check_expected_text(text, expected, length);
		}
	}
}

/* Checks the system instructions and the control registers against every general register. */
static void
test_enc_system(void)
{
	unsigned char expected[4];
	unsigned number;
	unsigned cr_index;
	unsigned length;
	unsigned rex;
	char text[TEXT_SIZE];
	static const unsigned cr_numbers[] = { 0, 2, 3, 4, 8 };

	/* The worked vectors. */
	run_vectors(system_vectors, ZC_COUNTOF(system_vectors));

	/* Each control register with each of the sixteen general registers, in both directions: REX.R from %cr8, REX.B from r8 to r15. */
	for (cr_index = 0;
	     cr_index < ZC_COUNTOF(cr_numbers);
	     cr_index++) {
		for (number = 0;
		     number < 16;
		     number++) {
			rex = 0;
			if (cr_numbers[cr_index] >= 8)
				rex |= 0x44;
			if (number >= 8)
				rex |= 0x41;
			length = 0;
			if (rex != 0)
				expected[length++] = (unsigned char)rex;
			expected[length++] = 0x0F;
			expected[length++] = 0x20;
			expected[length++] = (unsigned char)(0xC0 | ((cr_numbers[cr_index] & 7) << 3) | (number & 7));
			sprintf(text, "movq %%cr%u, %%%s", cr_numbers[cr_index], names64[number]);
			check_expected_text(text, expected, length);
			sprintf(text, "mov %%cr%u, %%%s", cr_numbers[cr_index], names64[number]);
			check_expected_text(text, expected, length);
			expected[length - 2] = 0x22;
			sprintf(text, "movq %%%s, %%cr%u", names64[number], cr_numbers[cr_index]);
			check_expected_text(text, expected, length);
			sprintf(text, "mov %%%s, %%cr%u", names64[number], cr_numbers[cr_index]);
			check_expected_text(text, expected, length);
		}
	}
}

/* Checks a register in each field of ModRM for every pair of the sixteen registers of each size. */
static void
test_enc_modrm_register(void)
{
	/* 64-bit, 32-bit, 16-bit and 8-bit moves: 89 /r with the operand-size prefix and REX the sizes need, 88 /r for bytes. */
	check_register_grid("movq", names64, 0, 1, 0x89, 0);
	check_register_grid("movl", names32, 0, 0, 0x89, 0);
	check_register_grid("movw", names16, 1, 0, 0x89, 0);
	check_register_grid("movb", names8, 0, 0, 0x88, 1);
}

/* Checks each form of a memory operand for each base register, displacement and index. */
static void
test_enc_modrm_memory(void)
{
	static const long displacements[] = { 0, 1, -1, 127, -128, 128, -129, 0x12345678L };
	static const unsigned scales[] = { 1, 2, 4, 8 };
	unsigned base;
	unsigned index;
	unsigned scale;
	unsigned displacement;

	/* The worked vectors. */
	run_vectors(modrm_memory_vectors, ZC_COUNTOF(modrm_memory_vectors));

	/* A base register with each displacement: no index, then each index but rsp (which cannot be one) with each scale. */
	for (base = 0;
	     base < 16;
	     base++) {
		for (displacement = 0;
		     displacement < ZC_COUNTOF(displacements);
		     displacement++) {
			check_memory_operand((int)base, -1, 1, displacements[displacement], 0);
			for (index = 0;
			     index < 16;
			     index++) {
				if (index == 4)
					continue;
				for (scale = 0;
				     scale < ZC_COUNTOF(scales);
				     scale++)
					check_memory_operand((int)base, (int)index, scales[scale], displacements[displacement], 0);
			}
		}

		/* A displacement of 0 written out, and the bare parentheses of the first case. */
		check_memory_operand((int)base, -1, 1, 0, 1);
	}

	/* No base: an index and a 32-bit displacement, even for 0. */
	for (index = 0;
	     index < 16;
	     index++) {
		if (index == 4)
			continue;
		for (scale = 0;
		     scale < ZC_COUNTOF(scales);
		     scale++) {
			check_memory_operand(-1, (int)index, scales[scale], 16, 0);
			check_memory_operand(-1, (int)index, scales[scale], 0, 1);
			check_memory_operand(-1, (int)index, scales[scale], -1, 0);
		}
	}
}

/* Checks the edges of each immediate width and the choice between the short and the long form. */
static void
test_enc_immediates(void)
{
	/* The worked vectors cover the edges: the short form up to 127, the long beyond, and the range errors are in the error test. */
	run_vectors(immediate_vectors, ZC_COUNTOF(immediate_vectors));
}

/* Checks the arithmetic, shift, multiply and divide instructions. */
static void
test_enc_alu_shift_mul_div(void)
{
	static const char sizes[] = "bwlq";
	unsigned char expected[12];
	char text[TEXT_SIZE];
	unsigned op;
	unsigned size;
	unsigned length;
	unsigned register_field;
	const char *registers8[2];

	/* The worked vectors. */
	run_vectors(alu_vectors, ZC_COUNTOF(alu_vectors));
	run_vectors(shift_vectors, ZC_COUNTOF(shift_vectors));

	/* The eight forms of each arithmetic instruction in the four sizes, on rdx (register 2) and rcx (1). */
	registers8[0] = "dl";
	registers8[1] = "cl";
	for (op = 0;
	     op < ZC_COUNTOF(alu_cases);
	     op++) {
		for (size = 0;
		     size < 4;
		     size++) {
			/* Register to register is the MR form: base opcode (+1 above 8 bits), reg = source rcx, rm = destination rdx. */
			if (size == 0)
				sprintf(text, "%s%c %%%s, %%%s", alu_cases[op].name, sizes[size], registers8[1], registers8[0]);
			else if (size == 1)
				sprintf(text, "%s%c %%cx, %%dx", alu_cases[op].name, sizes[size]);
			else if (size == 2)
				sprintf(text, "%s%c %%ecx, %%edx", alu_cases[op].name, sizes[size]);
			else
				sprintf(text, "%s%c %%rcx, %%rdx", alu_cases[op].name, sizes[size]);
			length = 0;
			if (size == 1) {
				expected[length] = 0x66;
				length++;
			}
			if (size == 3) {
				expected[length] = 0x48;
				length++;
			}
			expected[length] = (unsigned char)(alu_cases[op].base + 1);
			if (size == 0)
				expected[length] = (unsigned char)alu_cases[op].base;
			length++;
			expected[length] = 0xCA;
			length++;
			check_expected_text(text, expected, length);

			/* Memory to register is the RM form: base opcode + 2 (+1 above 8 bits), reg = destination rdx, rm = (rax). */
			if (size == 0)
				sprintf(text, "%s%c (%%rax), %%dl", alu_cases[op].name, sizes[size]);
			else if (size == 1)
				sprintf(text, "%s%c (%%rax), %%dx", alu_cases[op].name, sizes[size]);
			else if (size == 2)
				sprintf(text, "%s%c (%%rax), %%edx", alu_cases[op].name, sizes[size]);
			else
				sprintf(text, "%s%c (%%rax), %%rdx", alu_cases[op].name, sizes[size]);
			length = 0;
			if (size == 1) {
				expected[length] = 0x66;
				length++;
			}
			if (size == 3) {
				expected[length] = 0x48;
				length++;
			}
			expected[length] = (unsigned char)(alu_cases[op].base + 3);
			if (size == 0)
				expected[length] = (unsigned char)(alu_cases[op].base + 2);
			length++;
			expected[length] = 0x10;
			length++;
			check_expected_text(text, expected, length);

			/* An immediate of 5 on rdx: 80 /digit ib for bytes, 83 /digit ib above. */
			register_field = 0xC0 | (alu_cases[op].digit << 3) | 2;
			if (size == 0)
				sprintf(text, "%s%c $5, %%dl", alu_cases[op].name, sizes[size]);
			else if (size == 1)
				sprintf(text, "%s%c $5, %%dx", alu_cases[op].name, sizes[size]);
			else if (size == 2)
				sprintf(text, "%s%c $5, %%edx", alu_cases[op].name, sizes[size]);
			else
				sprintf(text, "%s%c $5, %%rdx", alu_cases[op].name, sizes[size]);
			length = 0;
			if (size == 1) {
				expected[length] = 0x66;
				length++;
			}
			if (size == 3) {
				expected[length] = 0x48;
				length++;
			}
			expected[length] = 0x83;
			if (size == 0)
				expected[length] = 0x80;
			length++;
			expected[length] = (unsigned char)register_field;
			length++;
			expected[length] = 5;
			length++;
			check_expected_text(text, expected, length);

			/* An immediate of 1000 on rdx (not in the sign-extended byte range): 81 /digit with 16 or 32 bits; bytes have no such form. */
			if (size == 0)
				continue;
			if (size == 1)
				sprintf(text, "%s%c $1000, %%dx", alu_cases[op].name, sizes[size]);
			else if (size == 2)
				sprintf(text, "%s%c $1000, %%edx", alu_cases[op].name, sizes[size]);
			else
				sprintf(text, "%s%c $1000, %%rdx", alu_cases[op].name, sizes[size]);
			length = 0;
			if (size == 1) {
				expected[length] = 0x66;
				length++;
			}
			if (size == 3) {
				expected[length] = 0x48;
				length++;
			}
			expected[length] = 0x81;
			length++;
			expected[length] = (unsigned char)register_field;
			length++;
			expected[length] = 0xE8;
			length++;
			expected[length] = 0x03;
			length++;
			if (size != 1) {
				expected[length] = 0;
				length++;
				expected[length] = 0;
				length++;
			}
			check_expected_text(text, expected, length);
		}
	}

	/* The shifts: C1 /digit ib by an immediate and D3 /digit by cl, in the four sizes (C0 and D2 for bytes), on rdx. */
	for (op = 0;
	     op < ZC_COUNTOF(shift_cases);
	     op++) {
		for (size = 0;
		     size < 4;
		     size++) {
			register_field = 0xC0 | (shift_cases[op].digit << 3) | 2;
			if (size == 0)
				sprintf(text, "%s%c $3, %%dl", shift_cases[op].name, sizes[size]);
			else if (size == 1)
				sprintf(text, "%s%c $3, %%dx", shift_cases[op].name, sizes[size]);
			else if (size == 2)
				sprintf(text, "%s%c $3, %%edx", shift_cases[op].name, sizes[size]);
			else
				sprintf(text, "%s%c $3, %%rdx", shift_cases[op].name, sizes[size]);
			length = 0;
			if (size == 1) {
				expected[length] = 0x66;
				length++;
			}
			if (size == 3) {
				expected[length] = 0x48;
				length++;
			}
			expected[length] = 0xC1;
			if (size == 0)
				expected[length] = 0xC0;
			length++;
			expected[length] = (unsigned char)register_field;
			length++;
			expected[length] = 3;
			length++;
			check_expected_text(text, expected, length);
			if (size == 0)
				sprintf(text, "%s%c %%cl, %%dl", shift_cases[op].name, sizes[size]);
			else if (size == 1)
				sprintf(text, "%s%c %%cl, %%dx", shift_cases[op].name, sizes[size]);
			else if (size == 2)
				sprintf(text, "%s%c %%cl, %%edx", shift_cases[op].name, sizes[size]);
			else
				sprintf(text, "%s%c %%cl, %%rdx", shift_cases[op].name, sizes[size]);
			length = 0;
			if (size == 1) {
				expected[length] = 0x66;
				length++;
			}
			if (size == 3) {
				expected[length] = 0x48;
				length++;
			}
			expected[length] = 0xD3;
			if (size == 0)
				expected[length] = 0xD2;
			length++;
			expected[length] = (unsigned char)register_field;
			length++;
			check_expected_text(text, expected, length);
		}
	}
}

/* Checks the sign and zero extending moves, address loads, push and pop. */
static void
test_enc_movsx_movzx(void)
{
	/* The worked vectors have every spelling of the extending moves. */
	run_vectors(movsx_vectors, ZC_COUNTOF(movsx_vectors));
}

/* Checks the jumps and calls, direct and indirect, and the sixteen conditional jumps. */
static void
test_enc_branches(void)
{
	unsigned char expected[8];
	char text[TEXT_SIZE];
	unsigned index;

	/* The indirect forms. */
	run_vectors(branch_vectors, ZC_COUNTOF(branch_vectors));

	/* Each condition by its name: the short form 70+cc with an 8-bit displacement, which is 0 for the label right behind. */
	for (index = 0;
	     index < ZC_COUNTOF(condition_cases);
	     index++) {
		sprintf(text, "j%s 1f\n1:", condition_cases[index].name);
		expected[0] = (unsigned char)(0x70 + condition_cases[index].code);
		expected[1] = 0;
		check_expected_text(text, expected, 2);
	}

	/* A backward jump and call to a label, resolved by the assembler: the displacement counts from the end, and a call has no short form. */
	check_expected_text("1: jmp 1b", (const unsigned char *)"\xEB\xFE", 2);
	check_expected_text("1: call 1b", (const unsigned char *)"\xE8\xFB\xFF\xFF\xFF", 5);
	check_expected_text("1: jne 1b", (const unsigned char *)"\x75\xFE", 2);
}

/* Checks that every condition alias makes the bytes of its condition. */
static void
test_enc_setcc_aliases(void)
{
	unsigned char expected[8];
	char text[TEXT_SIZE];
	unsigned index;

	/* The worked vectors. */
	run_vectors(setcc_vectors, ZC_COUNTOF(setcc_vectors));

	/* Each name on cl: 0F 90+cc with ModRM 11 000 001. */
	for (index = 0;
	     index < ZC_COUNTOF(condition_cases);
	     index++) {
		sprintf(text, "set%s %%cl", condition_cases[index].name);
		expected[0] = 0x0F;
		expected[1] = (unsigned char)(0x90 + condition_cases[index].code);
		expected[2] = 0xC1;
		check_expected_text(text, expected, 3);
	}
}

/* Checks the scalar SSE instructions between every pair of the XMM registers, and the moves with general registers. */
static void
test_enc_sse(void)
{
	unsigned char expected[8];
	char text[TEXT_SIZE];
	unsigned case_index;
	unsigned source;
	unsigned destination;
	unsigned length;
	unsigned rex;

	/* The worked vectors. */
	run_vectors(sse_vectors, ZC_COUNTOF(sse_vectors));

	/* Each instruction with each pair of registers: the mandatory prefix, REX with R for the high destination and B for the high source, 0F, the opcode, ModRM 11. */
	for (case_index = 0;
	     case_index < ZC_COUNTOF(sse_cases);
	     case_index++) {
		for (source = 0;
		     source < 16;
		     source++) {
			for (destination = 0;
			     destination < 16;
			     destination++) {
				sprintf(text, "%s %%xmm%u, %%xmm%u", sse_cases[case_index].name, source, destination);
				length = 0;
				if (sse_cases[case_index].prefix != 0) {
					expected[length] = (unsigned char)sse_cases[case_index].prefix;
					length++;
				}
				rex = 0;
				if (destination >= 8)
					rex |= 4;
				if (source >= 8)
					rex |= 1;
				if (rex != 0) {
					expected[length] = (unsigned char)(0x40 | rex);
					length++;
				}
				expected[length] = 0x0F;
				length++;
				expected[length] = (unsigned char)sse_cases[case_index].opcode;
				length++;
				expected[length] = (unsigned char)(0xC0 | ((destination & 7) << 3) | (source & 7));
				length++;
				check_expected_text(text, expected, length);
			}
		}
	}

	/* MOVQ between an XMM and a general register: 66 REX.W 0F 7E (to the general register) and 66 REX.W 0F 6E (from it). */
	for (source = 0;
	     source < 16;
	     source++) {
		for (destination = 0;
		     destination < 16;
		     destination++) {
			sprintf(text, "movq %%xmm%u, %%%s", source, names64[destination]);
			rex = 8;
			if (source >= 8)
				rex |= 4;
			if (destination >= 8)
				rex |= 1;
			expected[0] = 0x66;
			expected[1] = (unsigned char)(0x40 | rex);
			expected[2] = 0x0F;
			expected[3] = 0x7E;
			expected[4] = (unsigned char)(0xC0 | ((source & 7) << 3) | (destination & 7));
			check_expected_text(text, expected, 5);
			sprintf(text, "movq %%%s, %%xmm%u", names64[destination], source);
			expected[3] = 0x6E;
			check_expected_text(text, expected, 5);
		}
	}
}

/* Checks the x87 instructions, the memory forms and each register number of the register forms. */
static void
test_enc_x87(void)
{
	unsigned char expected[2];
	char format[TEXT_SIZE];
	char text[TEXT_SIZE];
	unsigned case_index;
	unsigned number;

	/* The worked vectors. */
	run_vectors(x87_vectors, ZC_COUNTOF(x87_vectors));

	/* Each register form with each register number: the second opcode byte has the number added. */
	for (case_index = 0;
	     case_index < ZC_COUNTOF(x87_register_cases);
	     case_index++) {
		for (number = 0;
		     number < 8;
		     number++) {
			strcpy(format, x87_register_cases[case_index].text);
			sprintf(text, format, number);
			expected[0] = (unsigned char)x87_register_cases[case_index].first;
			expected[1] = (unsigned char)(x87_register_cases[case_index].second + number);
			check_expected_text(text, expected, 2);
		}
	}
}

/* Checks the relocation each operand with a symbol leaves, and the distance to the end of the instruction. */
static void
test_enc_fixups(void)
{
	struct x64_asm_inst inst;
	struct x64_encoded encoded;
	const char *message;
	int status;

	/* The worked vectors give the bytes, relocation types, offsets and addends of every row of the relocation table. */
	run_reloc_vectors(reloc_vectors, ZC_COUNTOF(reloc_vectors));

	/* The encoder alone: a call target leaves one PC-relative fixup whose bias is -4 (the field is the last 4 bytes). */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "call";
	inst.operand_count = 1;
	inst.op[0].kind = X64_OPD_TARGET;
	inst.op[0].expr.symbol = 1;
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.length, 5);
	CHECK_U64(encoded.fixup_count, 1);
	CHECK_U64(encoded.fixups[0].offset, 1);
	CHECK_U64(encoded.fixups[0].size, 4);
	CHECK(encoded.fixups[0].pc_relative);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_X86_64_PLT32);
	CHECK_I64(encoded.fixups[0].pc_bias, -4);
	CHECK_U64(encoded.fixups[0].expr.symbol, 1);

	/* A RIP-relative store of an 8-bit immediate: the disp32 is followed by one byte, so the bias is -5. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movb";
	inst.operand_count = 2;
	inst.op[0].kind = X64_OPD_IMM;
	inst.op[0].expr.is_constant = 1;
	inst.op[0].expr.value = 1;
	inst.op[1].kind = X64_OPD_MEM;
	inst.op[1].base = X64_RIP;
	inst.op[1].scale = 1;
	inst.op[1].expr.symbol = 1;
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.length, 7);
	CHECK_U64(encoded.fixup_count, 1);
	CHECK_U64(encoded.fixups[0].offset, 2);
	CHECK(encoded.fixups[0].pc_relative);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_X86_64_PC32);
	CHECK_I64(encoded.fixups[0].pc_bias, -5);

	/* The same with a 32-bit immediate: -8. */
	inst.mnemonic = "movl";
	inst.op[0].expr.value = 100000;
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.length, 10);
	CHECK_I64(encoded.fixups[0].pc_bias, -8);

	/* An absolute address is not PC-relative: no bias and the 32S type. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movl";
	inst.operand_count = 2;
	inst.op[0].kind = X64_OPD_MEM;
	inst.op[0].scale = 1;
	inst.op[0].expr.symbol = 1;
	inst.op[1].kind = X64_OPD_REG;
	inst.op[1].reg = X64_RAX;
	inst.op[1].size = 4;
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.fixup_count, 1);
	CHECK(!encoded.fixups[0].pc_relative);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_X86_64_32S);
	CHECK_I64(encoded.fixups[0].pc_bias, 0);

	/* Two symbols in one instruction: the displacement counts to the end past the immediate, the immediate does not. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movq";
	inst.operand_count = 2;
	inst.op[0].kind = X64_OPD_IMM;
	inst.op[0].expr.symbol = 2;
	inst.op[1].kind = X64_OPD_MEM;
	inst.op[1].base = X64_RIP;
	inst.op[1].scale = 1;
	inst.op[1].expr.symbol = 1;
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.length, 11);
	CHECK_U64(encoded.fixup_count, 2);
	CHECK_U64(encoded.fixups[0].offset, 3);
	CHECK_I64(encoded.fixups[0].pc_bias, -8);
	CHECK_U64(encoded.fixups[1].offset, 7);
	CHECK_U64(encoded.fixups[1].reloc_type, ZC_R_X86_64_32S);
	CHECK_I64(encoded.fixups[1].pc_bias, 0);
}

/* Checks that the difference of two labels of one section is written as a number in a data directive, signed or unsigned, with no relocation. */
static void
test_enc_data_label_difference(void)
{
	static const unsigned char backward_long[] = { 0x90, 0x90, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x00, 0x00, 0x00 };
	static const unsigned char forward_long[] = { 0x01, 0x00, 0x00, 0x00, 0x90, 0x90 };
	static const unsigned char narrow[] = { 0x90, 0x90, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
	struct zc_obj obj;
	struct zc_diag diag;
	int status;

	/* A backward label difference is negative: a - b = 0 - 1 = -1 as four bytes (FF FF FF FF), b - a = 1. */
	check_expected_text(".text\n.La:\nnop\n.Lb:\nnop\n.long .La-.Lb\n.long .Lb-.La\n", backward_long, sizeof(backward_long));

	/* A label defined after the directive: g at 4 and f at 5 give f - g = 1. */
	check_expected_text(".text\n.long .Lf-.Lg\n.Lg:\nnop\n.Lf:\nnop\n", forward_long, sizeof(forward_long));

	/* Each size takes the signed and the unsigned range: -1 as one byte, two bytes and eight bytes. */
	check_expected_text(".text\n.La:\nnop\n.Lb:\nnop\n.byte .La-.Lb\n.short .La-.Lb\n.quad .La-.Lb\n", narrow, sizeof(narrow));

	/* A value outside both ranges is an error: 256 as one byte. */
	status = assemble_text(".data\n.La:\n.zero 256\n.Lb:\n.byte .Lb-.La\n", &obj, &diag);
	check_count++;
	if (status == 0) {
		sprintf(check_message, "a difference of 256 in a byte was accepted");
		check_fail(__FILE__, __LINE__, check_message);
	}

	zc_obj_free(&obj);

	/* A difference with a label of another section stays a relocation. */
	status = assemble_text(".text\n.La:\nnop\n.data\n.Lb:\n.long .La-.Lb\n", &obj, &diag);
	check_count++;
	if (status != 0) {
		sprintf(check_message, "a cross-section difference did not assemble");
		check_fail(__FILE__, __LINE__, check_message);
	} else {
		check_count++;
		if (zc_obj_find_section(&obj, ".data") == ZC_OBJ_NONE || zc_obj_section_at(&obj, zc_obj_find_section(&obj, ".data"))->relocs.count != 1) {
			sprintf(check_message, "a cross-section difference lost its relocation");
			check_fail(__FILE__, __LINE__, check_message);
		}
	}

	zc_obj_free(&obj);
}

/* Checks the writer of fixups: every field size and range, the types left to the linker, and local labels. */
static void
test_enc_apply_fixup(void)
{
	struct as_ctx ctx;
	struct zc_diag diag;
	struct as_fixup fixup;
	unsigned char place[8];
	unsigned char expected[8];
	size_t expected_length;
	unsigned index;
	unsigned count;
	char text[TEXT_SIZE];
	int status;

	/* The fixup writer is called through the operation table, with a context that only holds the diagnostic sink. */
	open_diagnostic_stream();
	zc_diag_init(&diag, "test_x64_enc", diagnostic_stream);
	memset(&ctx, 0, sizeof(ctx));
	ctx.diag = &diag;
	memset(&fixup, 0, sizeof(fixup));

	/* Each case: the status, and the bytes of the field after a write or the untouched field after a refusal or a relocation. */
	for (index = 0;
	     index < ZC_COUNTOF(fixup_cases);
	     index++) {
		memset(place, 0xAA, sizeof(place));
		fixup.reloc_type = fixup_cases[index].type;
		fixup.size = fixup_cases[index].size;
		status = x64_as_target_ops.apply_fixup(&ctx, &fixup, place, fixup_cases[index].value);
		sprintf(text, "type %u size %u value %ld", (unsigned)fixup_cases[index].type, fixup_cases[index].size, (long)fixup_cases[index].value);
		check_count++;
		if (status != fixup_cases[index].status) {
			sprintf(check_message, "[%s] returned %d, expected %d", text, status, fixup_cases[index].status);
			check_fail(__FILE__, __LINE__, check_message);
			continue;
		}
		if (status == 0) {
			expected_length = parse_hex(fixup_cases[index].bytes, expected, sizeof(expected));
			memset(expected + expected_length, 0xAA, sizeof(expected) - expected_length);
			check_bytes(text, place, sizeof(place), expected, sizeof(expected));
		} else {
			memset(expected, 0xAA, sizeof(expected));
			check_bytes(text, place, sizeof(place), expected, sizeof(expected));
		}
	}

	/* A refused fixup reported an error each time: the 16 range failures and the unknown types, counted from the cases. */
	count = 0;
	for (index = 0;
	     index < ZC_COUNTOF(fixup_cases);
	     index++) {
		if (fixup_cases[index].status == -1)
			count++;
	}
	CHECK_U64(diag.error_count, count);

	/* The padding of code is the one-byte no-operation, whatever the size. */
	memset(place, 0, sizeof(place));
	status = x64_as_target_ops.fill_code(place, 8);
	CHECK_I64(status, 0);
	memset(expected, 0x90, sizeof(expected));
	check_bytes("fill_code 8", place, 8, expected, 8);
	memset(place, 0, sizeof(place));
	status = x64_as_target_ops.fill_code(place, 3);
	CHECK_I64(status, 0);
	check_bytes("fill_code 3", place, 8, (const unsigned char *)"\x90\x90\x90\x00\x00\x00\x00\x00", 8);
	check_expected_text("nop\n.balign 4\nnop", (const unsigned char *)"\x90\x90\x90\x90\x90", 5);

	/* The relocation of a data directive by size, PC-relative or not, and with the one modifier a data value may carry. */
	CHECK_U64(x64_as_target_ops.data_reloc(1, 0, 0), 14);
	CHECK_U64(x64_as_target_ops.data_reloc(1, 1, 0), 15);
	CHECK_U64(x64_as_target_ops.data_reloc(2, 0, 0), 12);
	CHECK_U64(x64_as_target_ops.data_reloc(2, 1, 0), 13);
	CHECK_U64(x64_as_target_ops.data_reloc(4, 0, 0), 10);
	CHECK_U64(x64_as_target_ops.data_reloc(4, 1, 0), 2);
	CHECK_U64(x64_as_target_ops.data_reloc(8, 0, 0), 1);
	CHECK_U64(x64_as_target_ops.data_reloc(8, 1, 0), 24);
	CHECK_U64(x64_as_target_ops.data_reloc(3, 0, 0), 0);
	CHECK_U64(x64_as_target_ops.data_reloc(4, 0, 1), 0);
	CHECK_U64(x64_as_target_ops.data_reloc(4, 0, 7), 21);
	CHECK_U64(x64_as_target_ops.data_reloc(8, 0, 7), 17);
	CHECK_U64(x64_as_target_ops.data_reloc(4, 1, 7), 0);
	CHECK_U64(x64_as_target_ops.data_reloc(2, 0, 7), 0);

	/* The numbers of the modifiers, in either case, and the names that are none. */
	CHECK_U64(x64_as_target_ops.modifier("PLT"), 1);
	CHECK_U64(x64_as_target_ops.modifier("plt"), 1);
	CHECK_U64(x64_as_target_ops.modifier("GOTPCREL"), 2);
	CHECK_U64(x64_as_target_ops.modifier("tpoff"), 3);
	CHECK_U64(x64_as_target_ops.modifier("gottpoff"), 4);
	CHECK_U64(x64_as_target_ops.modifier("TLSGD"), 5);
	CHECK_U64(x64_as_target_ops.modifier("tlsld"), 6);
	CHECK_U64(x64_as_target_ops.modifier("DTPOFF"), 7);
	CHECK_U64(x64_as_target_ops.modifier("tlsdesc"), 0);
	CHECK_U64(x64_as_target_ops.modifier("tlscall"), 0);
	CHECK_U64(x64_as_target_ops.modifier("PL"), 0);
	CHECK_U64(x64_as_target_ops.modifier("PLTT"), 0);
	CHECK_U64(x64_as_target_ops.modifier(""), 0);

	/* The target directive hook: the code widths handled, any other directive left to the core. */
	count = (unsigned)diag.error_count;
	CHECK_I64(x64_as_target_ops.directive(&ctx, "code64", NULL), 1);
	CHECK_I64(x64_as_target_ops.directive(&ctx, "code32", NULL), 1);
	CHECK_I64(x64_as_target_ops.directive(&ctx, "code16", NULL), 1);
	CHECK_I64(x64_as_target_ops.directive(&ctx, "code16gcc", NULL), 1);
	CHECK_I64(x64_as_target_ops.directive(&ctx, "code64", NULL), 1);
	CHECK_U64(diag.error_count, count);
	CHECK_I64(x64_as_target_ops.directive(&ctx, "text", NULL), 0);
	CHECK_I64(x64_as_target_ops.directive(&ctx, "code", NULL), 0);
	CHECK_I64(x64_as_target_ops.directive(&ctx, ".code64", NULL), 0);

	/* A local label in the same section is resolved by the assembler through the writer: a call and a RIP-relative load. */
	check_expected_text("call 1f\nnop\n1: nop", (const unsigned char *)"\xE8\x01\x00\x00\x00\x90\x90", 7);
	check_expected_text("1: nop\nmovq 1b(%rip), %rax", (const unsigned char *)"\x90\x48\x8B\x05\xF8\xFF\xFF\xFF", 8);

	/* A backward reference that is too far for a 32-bit field cannot occur in one section here, so the range error is only reached through the cases above. */
}

/* Checks the LOCK prefix, the exchange instructions, the fence, the segment override and the thread-local operands. */
static void
test_enc_atomics_tls(void)
{
	/* The worked vectors: the prefix order, the exchange instructions in four sizes, the fence and %fs. */
	run_vectors(atomic_vectors, ZC_COUNTOF(atomic_vectors));

	/* The relocations of the thread-local operands and the 16 byte general dynamic sequence. */
	run_reloc_vectors(tls_vectors, ZC_COUNTOF(tls_vectors));
}

/* Checks that text the encoder cannot take is refused with an error. */
static void
test_enc_errors(void)
{
	struct x64_asm_inst inst;
	struct x64_encoded encoded;
	const char *message;
	unsigned index;
	int status;

	/* Every text of the list is refused and reported. */
	for (index = 0;
	     index < ZC_COUNTOF(rejected_texts);
	     index++)
		check_rejected(rejected_texts[index]);

	/* The code widths of this target, each with a nop (and an unknown directive is the core's error). */
	check_expected_text(".code64\nnop", (const unsigned char *)"\x90", 1);
	check_expected_text(".code32\nincl %eax\n.code16\nincw %ax\n.code64\nincl %eax", (const unsigned char *)"\x40\x40\xFF\xC0", 4);
	check_rejected(".code128");

	/* The encoder alone refuses more operands than any form has, and says why. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "nop";
	inst.operand_count = 4;
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, -1);
	CHECK(message != NULL);

	/* An unknown mnemonic is told apart from operands that do not fit. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "frobnicate";
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, -1);
	CHECK_STR(message, "unknown instruction");
	inst.mnemonic = "ret";
	inst.operand_count = 1;
	inst.op[0].kind = X64_OPD_REG;
	inst.op[0].reg = X64_RAX;
	inst.op[0].size = 8;
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, -1);
	CHECK_STR(message, "operand combination not supported");

	/* A memory operand built by hand that no parser would make: rsp as an index, a vector register as a base, a scale of 3, rip with an index. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movq";
	inst.operand_count = 2;
	inst.op[0].kind = X64_OPD_MEM;
	inst.op[0].base = X64_RAX;
	inst.op[0].index = X64_RSP;
	inst.op[0].scale = 1;
	inst.op[0].expr.is_constant = 1;
	inst.op[1].kind = X64_OPD_REG;
	inst.op[1].reg = X64_RBX;
	inst.op[1].size = 8;
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, -1);
	CHECK_STR(message, "invalid memory operand");
	inst.op[0].index = X64_RCX;
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	inst.op[0].scale = 3;
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, -1);
	inst.op[0].scale = 1;
	inst.op[0].base = X64_XMM1;
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, -1);
	inst.op[0].base = X64_RIP;
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, -1);
	inst.op[0].index = CG_REG_NONE;
	status = x64_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.length, 7);

	/* Instructions that stand next to a refused one are still assembled: an error does not stop the rest. */
	check_rejected("movq %eax, %rbx\nnop");
}

/*
 * Checks the upper case spellings: the mnemonic, the prefix words and the
 * registers are read in any case and give the bytes of the lower case ones.
 */
static void
test_enc_upper_case(void)
{
	static const struct {
		const char *upper;
		const char *lower;
	} pairs[] = {
		{ "MOVL %EAX, %EBX", "movl %eax, %ebx" },
		{ "MovL %eax, %eBx", "movl %eax, %ebx" },
		{ "movq %RAX, %rbx", "movq %rax, %rbx" },
		{ "movw %ax, %DS", "movw %ax, %ds" },
		{ "REP; MOVSB", "rep; movsb" },
		{ "LOCK; ADDL $1, (%RBX)", "lock; addl $1, (%rbx)" },
		{ "LOCK", "lock" },
		{ "REP", "rep" },
		{ "DATA16 NOP", "data16 nop" },
		{ "Data16 nop", "data16 nop" },
		{ "ADDR32 NOP", "addr32 nop" },
		{ "REX64 NOP", "rex64 nop" },
		{ "FS MOVL (%RBX), %EAX", "fs movl (%rbx), %eax" },
		{ "Gs movl (%rbx), %eax", "gs movl (%rbx), %eax" },
		{ "CS MOVL (%RBX), %EAX", "cs movl (%rbx), %eax" },
		{ "DS NOP", "ds nop" },
		{ "MOVQ %FS:0, %RAX", "movq %fs:0, %rax" },
		{ "movl %Gs:(%RBX), %eax", "movl %gs:(%rbx), %eax" },
		{ "MOVW %DS, %AX", "movw %ds, %ax" },
		{ "FADD %ST(1), %ST", "fadd %st(1), %st" },
		{ "JMP *%RAX", "jmp *%rax" },
		{ "CALL *8(%RBX,%RCX,4)", "call *8(%rbx,%rcx,4)" },
		{ "LEAQ 8(%RIP), %RAX", "leaq 8(%rip), %rax" },
		{ "MOVB %AH, %BL", "movb %ah, %bl" },
		{ "MOVD %XMM0, %EAX", "movd %xmm0, %eax" },
		{ "MOVQ %CR0, %RAX", "movq %cr0, %rax" },
		{ "MOVQ %DR7, %RAX", "movq %dr7, %rax" },
		{ "JNE 1f\n1:", "jne 1f\n1:" },
		{ "SETNE %AL", "setne %al" },
		{ "CMOVNE %EAX, %EBX", "cmovne %eax, %ebx" },
		{ "INB %DX, %AL", "inb %dx, %al" },
		{ "PUSHQ %R15", "pushq %r15" },
		{ "MOVSLQ %EAX, %RBX", "movslq %eax, %rbx" },
		{ "MOVSXD %EAX, %RBX", "movsxd %eax, %rbx" },
		{ "CQTO", "cqto" },
		{ "STOSB", "stosb" },
		{ "NOPW 0(%RAX,%RAX,1)", "nopw 0(%rax,%rax,1)" },
		{ "ENDBR64", "endbr64" },
		{ "SYSCALL", "syscall" },
		{ "RET", "ret" }
	};
	static const struct x64_vector gnu_only[] = {
		/* LLVM refuses an upper case mnemonic after a repeat or lock prefix, so these are compared with GNU as alone. */
		{ "REP MOVSB", "F3 A4", "REP then MOVSB = A4" },
		{ "Rep Movsb", "F3 A4", "REP then MOVSB = A4" },
		{ "REP STOSQ", "F3 48 AB", "REP then REX.W STOSQ = AB" },
		{ "REPNE SCASB", "F2 AE", "REPNE then SCASB = AE" },
		{ "LOCK ADDL $1, (%RBX)", "F0 83 03 01", "LOCK then ADD r/m32,imm8 = 83 /0 ib, rm=rbx: ModRM 00 000 011" }
	};
	static const char *const rejected[] = {
		/* GNU as refuses es and ss as prefix words; a segment register alone is a prefix in lower case only. */
		"ES MOVL (%RBX), %EAX", "SS MOVL (%RBX), %EAX", "ES NOP", "SS NOP", "ES", "SS", "CS", "DS", "FS", "GS"
	};
	static const struct x64_vector set_named = {
		".set rax, 5\n\tmovq %RAX, %rbx", "48 89 C3", "MOV r/m64,r64 = REX.W 89 /r; reg=rax rm=rbx: ModRM 11 000 011"
	};
	struct zc_obj upper;
	struct zc_obj lower;
	struct zc_diag upper_diag;
	struct zc_diag lower_diag;
	const struct zc_obj_section *upper_text;
	const struct zc_obj_section *lower_text;
	unsigned index;
	int upper_status;
	int lower_status;
	int different;

	for (index = 0;
	     index < ZC_COUNTOF(pairs);
	     index++) {
		/* Both spellings assemble. */
		upper_status = assemble_text(pairs[index].upper, &upper, &upper_diag);
		lower_status = assemble_text(pairs[index].lower, &lower, &lower_diag);
		check_count++;
		if (upper_status != 0 || lower_status != 0 || upper_diag.error_count != 0 || lower_diag.error_count != 0) {
			sprintf(check_message, "[%s] or [%s] did not assemble", pairs[index].upper, pairs[index].lower);
			check_fail(__FILE__, __LINE__, check_message);
			zc_obj_free(&upper);
			zc_obj_free(&lower);
			continue;
		}

		/* The bytes are the same. */
		upper_text = text_section(&upper);
		lower_text = text_section(&lower);
		different = upper_text->data.length != lower_text->data.length;
		if (!different)
			different = memcmp(upper_text->data.data, lower_text->data.data, lower_text->data.length) != 0;
		check_count++;
		if (different) {
			sprintf(check_message, "[%s] is not the bytes of [%s]", pairs[index].upper, pairs[index].lower);
			check_fail(__FILE__, __LINE__, check_message);
		}
		zc_obj_free(&upper);
		zc_obj_free(&lower);
	}

	/* The prefixed ones that only GNU as reads. */
	for (index = 0; index < ZC_COUNTOF(gnu_only); index++)
		check_vector(&gnu_only[index]);

	/* The upper case words neither assembler takes, or only one does. */
	for (index = 0; index < ZC_COUNTOF(rejected); index++)
		check_rejected(rejected[index]);

	/* A register stays the register when .set has defined its name. */
	check_vector(&set_named);
}

/* Checks that every mnemonic of the encoder has at least one vector. */
static void
test_enc_every_mnemonic_has_vector(void)
{
	static const char sizes[] = "bwlq";
	char name[32];
	unsigned stem;
	unsigned size;
	unsigned index;

	/* The mnemonics with no size letter to add. */
	for (index = 0;
	     index < ZC_COUNTOF(plain_mnemonics);
	     index++)
		check_mnemonic_has_vector(plain_mnemonics[index]);

	/* The mnemonics that exist in the four sizes. */
	for (stem = 0;
	     stem < ZC_COUNTOF(sized_stems);
	     stem++) {
		for (size = 0;
		     size < 4;
		     size++) {
			sprintf(name, "%s%c", sized_stems[stem], sizes[size]);
			check_mnemonic_has_vector(name);
		}
	}

	/* The conditional jumps, sets and moves: every name was assembled by the loops of their tests, which run over this very table. */
	CHECK_U64(ZC_COUNTOF(condition_cases), 30);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_enc_crt_instructions();
	test_enc_rex_bits();
	test_enc_modrm_register();
	test_enc_modrm_memory();
	test_enc_immediates();
	test_enc_alu_shift_mul_div();
	test_enc_movsx_movzx();
	test_enc_branches();
	test_enc_setcc_aliases();
	test_enc_sse();
	test_enc_x87();
	test_enc_fixups();
	test_enc_data_label_difference();
	test_enc_apply_fixup();
	test_enc_atomics_tls();
	test_enc_size_letters();
	test_enc_string_operands();
	test_enc_handwritten();
	test_enc_system();
	test_enc_errors();
	test_enc_upper_case();
	test_enc_every_mnemonic_has_vector();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_enc");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
