/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the i386 encoder against bytes worked out by hand from the instruction set reference.
 *
 * The expected bytes follow the Intel SDM Vol. 2: the opcode tables of each
 * instruction's page, Chapter 2 (the ModRM and SIB bytes, Tables 2-2 and
 * 2-3), and the relocation table of the System V Intel386 ABI.  Each row of
 * a table of vectors says how its bytes follow.  The host assembler was used
 * afterwards only to compare: where it chooses another valid encoding (the
 * accumulator short forms, the 83 /n form for a 16-bit or 32-bit operand
 * whose immediate sign-extends from a byte, D0/D1 for a shift by one, a
 * short jump, the one-byte increment), the table keeps the form this encoder
 * is designed to write.
 *
 * Most tests assemble a line of text and compare the bytes and relocations
 * of the resulting object, which tests the operand parser, the encoder and
 * the fixup hooks together.  The tests of the encoder alone call it with
 * parsed operands built by hand.  The assembler core is given a target of
 * this file's own (a copy of an existing target's description with another
 * name) and an operation table made of the hooks of this encoder: the
 * target is consulted only for the size of an alignment unit and the
 * comment character, which no line of these tests depends on.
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
#include "i386/i386.h"

/* The longest instruction text or byte string any test builds. */
#define TEXT_SIZE	256

/* The most bytes any test assembles. */
#define BYTES_SIZE	64

/* The size of the line the diagnostics of a failed check are formatted into. */
#define MESSAGE_SIZE	1024

/*
 * One text of assembly and the bytes it assembles to, with how the manual gives them.
 */
struct i386_vector {
	const char *text;		/* AT&T text of one statement or more, separated by newlines */
	const char *bytes;		/* the expected contents of .text, as hex bytes */
	const char *derivation;		/* how the bytes follow from the manual */
};

/*
 * One relocation an assembly is expected to leave in .text.
 */
struct i386_expected_reloc {
	uint32_t type;			/* the R_386_* number */
	uint64_t offset;		/* within .text */
	int64_t addend;
	const char *symbol;		/* the name of the symbol, or NULL when it is not checked */
};

/*
 * One text of assembly with its bytes and the relocations it leaves.
 */
struct i386_reloc_vector {
	const char *text;
	const char *bytes;
	unsigned reloc_count;
	struct i386_expected_reloc relocs[2];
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
 * One arithmetic instruction of the x87 and the opcode bytes of its register forms.
 */
struct x87_arithmetic {
	const char *name;
	unsigned digit;			/* the /digit of the memory forms D8 /d and DC /d */
	unsigned st_destination;	/* D8 xx+i: st(0) = st(0) op st(i) */
	unsigned sti_destination;	/* DC xx+i: st(i) = st(i) op st(0) */
	unsigned pop;			/* DE xx+i: the same, then pop */
};

/*
 * One arithmetic or logic instruction of the group that shares 80, 81 and 83: its first opcode and its /digit.
 */
struct alu_instruction {
	const char *name;
	unsigned opcode;		/* the r/m8,r8 opcode; +1 is r/m32,r32, +2 is r8,r/m8, +3 is r32,r/m32 */
	unsigned digit;
};

/*
 * One condition name and the tttn code the manual gives it.
 */
struct condition_case {
	const char *name;
	unsigned code;
};

/*
 * The assembler core's target for these tests: the i386 target itself.
 * It is filled once by main and lives to the end of the program.
 */
static const struct zc_target *test_target;

/*
 * The operation table of these tests: a copy of the table the assembler finds for i386.
 * It is filled once by main and lives to the end of the program.
 */
static struct as_target_ops test_ops;

/*
 * Where the assembler's messages go in the tests: a scratch file nobody reads.
 */
static FILE *diagnostic_stream;

/* The line a failed check names, kept apart so the text it quotes can be long. */
static char check_message[MESSAGE_SIZE];

/* The names of the general registers by size, in hardware number order. */
static const char *const names32[8] = {
	"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"
};
static const char *const names16[8] = {
	"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"
};
static const char *const names8[8] = {
	"al", "cl", "dl", "bl", "ah", "ch", "dh", "bh"
};

/* The names of the segment registers, in the order of their numbers. */
static const char *const segment_names[6] = {
	"es", "cs", "ss", "ds", "fs", "gs"
};

/*
 * The arithmetic and logic instructions: the base opcode of each and the /digit of the 80, 81 and 83 forms.
 *
 * Values referenced: [SDM2] Vol.2 ADD, OR, ADC, SBB, AND, SUB, XOR and CMP instruction pages, Opcode tables.
 */
static const struct alu_instruction alu_instructions[] = {
	{ "add", 0x00, 0 }, { "or", 0x08, 1 }, { "adc", 0x10, 2 }, { "sbb", 0x18, 3 },
	{ "and", 0x20, 4 }, { "sub", 0x28, 5 }, { "xor", 0x30, 6 }, { "cmp", 0x38, 7 }
};

/*
 * The x87 arithmetic instructions: the /digit of the memory forms and the second opcode byte of each register form.
 * The DC and DE columns (a register destination) are the opcodes the GNU assembler's AT&T syntax gives each name:
 * fsub with a register destination is DC E0+i, the opcode the manual calls FSUBR, and so on.
 *
 * Values referenced: [SDM2] Vol.2 FADD, FMUL, FSUB, FSUBR, FDIV and FDIVR instruction pages, Opcode tables
 * (D8 /d, DC /d; D8 xx+i, DC xx+i, DE xx+i).
 */
static const struct x87_arithmetic x87_arithmetics[] = {
	{ "fadd", 0, 0xC0, 0xC0, 0xC0 },
	{ "fmul", 1, 0xC8, 0xC8, 0xC8 },
	{ "fsub", 4, 0xE0, 0xE0, 0xE0 },
	{ "fsubr", 5, 0xE8, 0xE8, 0xE8 },
	{ "fdiv", 6, 0xF0, 0xF0, 0xF0 },
	{ "fdivr", 7, 0xF8, 0xF8, 0xF8 }
};

/*
 * The one-operand x87 instructions whose second opcode byte takes the register number, with their first byte.
 *
 * Values referenced: [SDM2] Vol.2 FLD, FST, FSTP, FXCH, FCOM, FCOMP, FUCOM, FUCOMP pages.
 */
static const struct {
	const char *text;		/* printf format taking the register number */
	unsigned first;
	unsigned second;
} x87_register_cases[] = {
	{ "fld %%st(%u)", 0xD9, 0xC0 },
	{ "fst %%st(%u)", 0xDD, 0xD0 },
	{ "fstp %%st(%u)", 0xDD, 0xD8 },
	{ "fxch %%st(%u)", 0xD9, 0xC8 },
	{ "fcom %%st(%u)", 0xD8, 0xD0 },
	{ "fcomp %%st(%u)", 0xD8, 0xD8 },
	{ "fucom %%st(%u)", 0xDD, 0xE0 },
	{ "fucomp %%st(%u)", 0xDD, 0xE8 },
	{ "fcomip %%st(%u), %%st", 0xDF, 0xF0 },
	{ "fucomip %%st(%u), %%st", 0xDF, 0xE8 }
};

/*
 * The condition names and aliases with the tttn code each stands for.
 *
 * Values referenced: [SDM2] Vol.2 Appendix B.1.4.7, Table B-10, and the Jcc page.
 */
static const struct condition_case condition_cases[] = {
	{ "o", 0 }, { "no", 1 }, { "b", 2 }, { "ae", 3 }, { "e", 4 }, { "ne", 5 }, { "be", 6 }, { "a", 7 },
	{ "s", 8 }, { "ns", 9 }, { "p", 10 }, { "np", 11 }, { "l", 12 }, { "ge", 13 }, { "le", 14 }, { "g", 15 },
	{ "c", 2 }, { "nae", 2 }, { "nb", 3 }, { "nc", 3 }, { "z", 4 }, { "nz", 5 }, { "na", 6 }, { "nbe", 7 },
	{ "pe", 10 }, { "po", 11 }, { "nge", 12 }, { "nl", 13 }, { "ng", 14 }, { "nle", 15 }
};

/*
 * The instructions of the C runtime start files, the system call stubs and setjmp, and the forms around them.
 */
static const struct i386_vector crt_vectors[] = {
	{ "xorl %ebp, %ebp", "31 ED", "XOR r/m32,r32 = 31 /r; reg=ebp(5) rm=ebp(5): ModRM 11 101 101" },
	{ "movl %esp, %esi", "89 E6", "MOV r/m32,r32 = 89 /r; reg=esp(4) rm=esi(6): ModRM 11 100 110" },
	{ "movl %esi, %esp", "89 F4", "reg=esi(6) rm=esp(4): ModRM 11 110 100" },
	{ "pushl %esi", "56", "PUSH r32 = 50+rd; esi=6" },
	{ "pushl %ebp", "55", "50+5" },
	{ "pushl %edi", "57", "50+7" },
	{ "pushl %ebx", "53", "50+3" },
	{ "pushl %edx", "52", "50+2" },
	{ "pushl %ecx", "51", "50+1" },
	{ "pushl %eax", "50", "50+0" },
	{ "popl %ebx", "5B", "POP r32 = 58+rd; 58+3" },
	{ "popl %esi", "5E", "58+6" },
	{ "popl %edi", "5F", "58+7" },
	{ "popl %ebp", "5D", "58+5" },
	{ "addl $4, %esp", "83 C4 04", "ADD r/m32,imm8 = 83 /0 ib; ModRM 11 000 100" },
	{ "addl $12, %esp", "83 C4 0C", "same, imm8 0C" },
	{ "subl $4, %esp", "83 EC 04", "SUB r/m32,imm8 = 83 /5 ib; ModRM 11 101 100" },
	{ "subl $12, %esp", "83 EC 0C", "same, imm8 0C" },
	{ "andl $-16, %esp", "83 E4 F0", "AND r/m32,imm8 = 83 /4 ib; ModRM 11 100 100; -16 = F0" },
	{ "jmp *%eax", "FF E0", "JMP r/m32 = FF /4; ModRM 11 100 000" },
	{ "call *%esi", "FF D6", "CALL r/m32 = FF /2; ModRM 11 010 110" },
	{ "jmp *20(%ecx)", "FF 61 14", "FF /4; mod 01 rm ecx(1): ModRM 01 100 001; disp8 14" },
	{ "movl 20(%esp), %eax", "8B 44 24 14", "MOV r32,r/m32 = 8B /r; reg=eax; esp base needs SIB: mod 01 rm 100 -> 44; SIB 24; disp8 14" },
	{ "movl 24(%esp), %ebx", "8B 5C 24 18", "reg=ebx(3): ModRM 01 011 100" },
	{ "movl 28(%esp), %ecx", "8B 4C 24 1C", "reg=ecx(1): ModRM 01 001 100" },
	{ "movl 32(%esp), %edx", "8B 54 24 20", "reg=edx(2): ModRM 01 010 100" },
	{ "movl 36(%esp), %esi", "8B 74 24 24", "reg=esi(6): ModRM 01 110 100" },
	{ "movl 40(%esp), %edi", "8B 7C 24 28", "reg=edi(7): ModRM 01 111 100" },
	{ "movl 44(%esp), %ebp", "8B 6C 24 2C", "reg=ebp(5): ModRM 01 101 100" },
	{ "movl 4(%esp), %ecx", "8B 4C 24 04", "reg=ecx; disp8 04" },
	{ "movl 8(%esp), %edx", "8B 54 24 08", "reg=edx; disp8 08" },
	{ "movl (%esp), %eax", "8B 04 24", "mod 00 reg 000 rm 100 -> 04; SIB 24 (no index, base esp)" },
	{ "movl (%esp), %ebx", "8B 1C 24", "reg=ebx(3): ModRM 00 011 100" },
	{ "int $0xc2", "CD C2", "INT imm8 = CD ib" },
	{ "ret", "C3", "RET = C3" },
	{ "ud2", "0F 0B", "UD2 = 0F 0B" },
	{ "xorl %edx, %edx", "31 D2", "31 /r; reg=edx(2) rm=edx(2)" },
	{ "movl %ebx, 0(%ecx)", "89 19", "MOV r/m32,r32 = 89 /r; reg=ebx(3); a displacement of 0 is left out: mod 00 rm ecx(1): ModRM 00 011 001" },
	{ "movl %esi, 4(%ecx)", "89 71 04", "reg=esi(6): ModRM 01 110 001; disp8 04" },
	{ "movl %edi, 8(%ecx)", "89 79 08", "reg=edi(7): ModRM 01 111 001; disp8 08" },
	{ "movl %ebp, 12(%ecx)", "89 69 0C", "reg=ebp(5): ModRM 01 101 001; disp8 0C" },
	{ "movl %eax, 16(%ecx)", "89 41 10", "reg=eax: ModRM 01 000 001; disp8 10" },
	{ "movl %eax, 20(%ecx)", "89 41 14", "disp8 14" },
	{ "leal 4(%esp), %eax", "8D 44 24 04", "LEA r32,m = 8D /r; mod 01 reg 000 rm 100 -> 44; SIB 24; disp8 04" },
	{ "movl 0(%ecx), %ebx", "8B 19", "8B /r; reg=ebx(3) rm=(ecx): ModRM 00 011 001" },
	{ "movl 4(%ecx), %esi", "8B 71 04", "ModRM 01 110 001" },
	{ "movl 8(%ecx), %edi", "8B 79 08", "ModRM 01 111 001" },
	{ "movl 12(%ecx), %ebp", "8B 69 0C", "ModRM 01 101 001" },
	{ "movl 16(%ecx), %esp", "8B 61 10", "reg=esp(4): ModRM 01 100 001" },
	{ "movl (%ebx), %eax", "8B 03", "reg=eax rm=(ebx): ModRM 00 000 011" },
	{ "leal 4(%ebx), %ecx", "8D 4B 04", "LEA = 8D /r; ModRM 01 001 011; disp8 04" },
	{ "leal 8(%ebx,%eax,4), %edx", "8D 54 83 08", "reg=edx(2): ModRM 01 010 100 -> 54; SIB scale 4 = 10, index eax = 000, base ebx = 011 -> 83; disp8 08" },
	{ "movl (%esi), %eax", "8B 06", "ModRM 00 000 110" },
	{ "leal 4(%esi), %ecx", "8D 4E 04", "ModRM 01 001 110" },
	{ "leal 8(%esi,%eax,4), %edx", "8D 54 86 08", "ModRM 01 010 100; SIB 10 000 110" },
	{ "movl $169, %eax", "B8 A9 00 00 00", "MOV r32,imm32 = B8+rd id; 169 = A9" },
	{ "movl $1, %eax", "B8 01 00 00 00", "B8+0" },
	{ "movl $127, %ebx", "BB 7F 00 00 00", "B8+3" },
	{ "movl $80, %eax", "B8 50 00 00 00", "80 = 50" },
	{ "testl %eax, %eax", "85 C0", "TEST r/m32,r32 = 85 /r; ModRM 11 000 000" },
	{ "movl %ebp, %esp", "89 EC", "reg=ebp(5) rm=esp(4): ModRM 11 101 100" },
	{ "movl %esp, %ebx", "89 E3", "reg=esp(4) rm=ebx(3): ModRM 11 100 011" },
	{ "movl %esp, %ecx", "89 E1", "reg=esp(4) rm=ecx(1): ModRM 11 100 001" },
	{ "movl (%esi), %eax", "8B 06", "see above" },
	{ "movl (%ebx), %eax", "8B 03", "see above" },
};

/*
 * The move, extension and address instructions in their byte, word and long forms.
 */
static const struct i386_vector mov_vectors[] = {
	{ "movb %al, %bl", "88 C3", "MOV r/m8,r8 = 88 /r; reg=al(0) rm=bl(3): ModRM 11 000 011" },
	{ "movb %ah, %al", "88 E0", "reg=ah(4) rm=al(0): ModRM 11 100 000" },
	{ "movb %bh, %dl", "88 FA", "reg=bh(7) rm=dl(2): ModRM 11 111 010" },
	{ "movb %cl, %ch", "88 CD", "reg=cl(1) rm=ch(5): ModRM 11 001 101" },
	{ "movb $1, %al", "B0 01", "MOV r8,imm8 = B0+rb; al=0" },
	{ "movb $255, %bh", "B7 FF", "B0+7 (bh = 7)" },
	{ "movb $-1, %cl", "B1 FF", "B0+1; -1 is the byte FF" },
	{ "movb $5, (%eax)", "C6 00 05", "MOV r/m8,imm8 = C6 /0 ib; ModRM 00 000 000" },
	{ "movb $5, 4(%ebx)", "C6 43 04 05", "ModRM 01 000 011; disp8 04; imm8 05" },
	{ "movb (%eax), %cl", "8A 08", "MOV r8,r/m8 = 8A /r; reg=cl(1) rm=(eax): ModRM 00 001 000" },
	{ "movb %cl, 4(%ebx)", "88 4B 04", "88 /r; ModRM 01 001 011; disp8 04" },
	{ "movb %dh, (%esp)", "88 34 24", "reg=dh(6): ModRM 00 110 100; SIB 24" },
	{ "movw %ax, %bx", "66 89 C3", "operand-size prefix 66, 89 /r; reg=ax rm=bx(3): ModRM 11 000 011" },
	{ "movw $1, %ax", "66 B8 01 00", "66 B8+rw iw" },
	{ "movw $65535, %ax", "66 B8 FF FF", "iw FFFF" },
	{ "movw $-1, (%eax)", "66 C7 00 FF FF", "66 C7 /0 iw; ModRM 00 000 000" },
	{ "movw (%eax), %cx", "66 8B 08", "66 8B /r; reg=cx(1) rm=(eax)" },
	{ "movw %cx, (%esp)", "66 89 0C 24", "66 89 /r; ModRM 00 001 100; SIB 24" },
	{ "movw %si, %di", "66 89 F7", "reg=si(6) rm=di(7): ModRM 11 110 111" },
	{ "movw %sp, %bp", "66 89 E5", "reg=sp(4) rm=bp(5): ModRM 11 100 101" },
	{ "movl $0, %eax", "B8 00 00 00 00", "B8+0 id" },
	{ "movl $-1, %edx", "BA FF FF FF FF", "B8+2; id FFFFFFFF" },
	{ "movl $0x12345678, %edi", "BF 78 56 34 12", "B8+7; id little endian" },
	{ "movl $0xffffffff, %eax", "B8 FF FF FF FF", "an operand of 32 bits takes 0..2^32-1" },
	{ "movl $5, (%eax)", "C7 00 05 00 00 00", "MOV r/m32,imm32 = C7 /0 id; ModRM 00 000 000" },
	{ "movl $5, 4(%ebp)", "C7 45 04 05 00 00 00", "ModRM 01 000 101; disp8 04; id 5" },
	{ "movl $-2, 8(%esp)", "C7 44 24 08 FE FF FF FF", "ModRM 01 000 100; SIB 24; disp8 08; id FFFFFFFE" },
	{ "movl $0x7fffffff, %esp", "BC FF FF FF 7F", "B8+4" },
	{ "movl %eax, %ebx", "89 C3", "89 /r; reg=eax rm=ebx" },
	{ "movl %ebx, %eax", "89 D8", "reg=ebx(3) rm=eax(0): ModRM 11 011 000" },
	{ "movl (%eax), %ebx", "8B 18", "8B /r; reg=ebx rm=(eax): ModRM 00 011 000" },
	{ "movl %ebx, (%eax)", "89 18", "89 /r; same ModRM" },
	{ "movzbl %al, %eax", "0F B6 C0", "MOVZX r32,r/m8 = 0F B6 /r; reg=eax rm=al" },
	{ "movzbl %bl, %ecx", "0F B6 CB", "reg=ecx(1) rm=bl(3): ModRM 11 001 011" },
	{ "movzbl %ah, %eax", "0F B6 C4", "rm=ah(4): ModRM 11 000 100" },
	{ "movzbl (%eax), %edx", "0F B6 10", "reg=edx(2): ModRM 00 010 000" },
	{ "movzbl 3(%esi), %ebx", "0F B6 5E 03", "reg=ebx(3) mod 01 rm esi(6): ModRM 01 011 110; disp8 03" },
	{ "movzwl %ax, %eax", "0F B7 C0", "MOVZX r32,r/m16 = 0F B7 /r" },
	{ "movzwl 2(%esp), %ecx", "0F B7 4C 24 02", "ModRM 01 001 100; SIB 24; disp8 02" },
	{ "movzwl %dx, %esi", "0F B7 F2", "reg=esi(6) rm=dx(2): ModRM 11 110 010" },
	{ "movsbl %cl, %eax", "0F BE C1", "MOVSX r32,r/m8 = 0F BE /r; reg=eax rm=cl(1)" },
	{ "movsbl 1(%ebx), %edx", "0F BE 53 01", "ModRM 01 010 011; disp8 01" },
	{ "movswl %dx, %ebx", "0F BF DA", "MOVSX r32,r/m16 = 0F BF /r; reg=ebx(3) rm=dx(2): ModRM 11 011 010" },
	{ "movswl (%ecx), %eax", "0F BF 01", "ModRM 00 000 001" },
	{ "movzbw %al, %cx", "66 0F B6 C8", "MOVZX r16,r/m8 = 66 0F B6 /r; reg=cx(1) rm=al(0): ModRM 11 001 000" },
	{ "movsbw %bl, %ax", "66 0F BE C3", "MOVSX r16,r/m8 = 66 0F BE /r; reg=ax rm=bl(3)" },
	{ "leal (%eax), %ebx", "8D 18", "LEA = 8D /r; reg=ebx rm=(eax)" },
	{ "leal 1(%eax,%eax), %ecx", "8D 4C 00 01", "ModRM 01 001 100; SIB scale 1 index eax base eax = 00 000 000; disp8 01" },
	{ "leal (%eax,%eax,2), %eax", "8D 04 40", "mod 00 reg 000 rm 100 -> 04; SIB 01 000 000 = 40" },
	{ "leal -8(%ebp), %eax", "8D 45 F8", "ModRM 01 000 101; disp8 F8" },
	{ "leal 0x100(%ebx), %eax", "8D 83 00 01 00 00", "256 is not a disp8: mod 10 reg 000 rm 011 -> 83; disp32" },
};

/*
 * The eight arithmetic and logic instructions in their register, memory and immediate forms (the base opcodes and the /digit of each are worked out by hand).
 */
static const struct i386_vector alu_vectors[] = {
	{ "addl %ecx, %edx", "01 CA", "ADD r/m32,r32 = 01 /r; reg=ecx(1) rm=edx(2): ModRM 11 001 010" },
	{ "addl (%eax), %edx", "03 10", "ADD r32,r/m32 = 03 /r; reg=edx(2) rm=(eax): ModRM 00 010 000" },
	{ "addl %ecx, (%ebx)", "01 0B", "01 /r with a memory destination: ModRM 00 001 011" },
	{ "addl $1, %eax", "83 C0 01", "ADD r/m32,imm8 = 83 /0 ib; ModRM 11 000 000" },
	{ "addl $1000, %esi", "81 C6 E8 03 00 00", "81 /0 id; ModRM 11 000 110; 1000 = 03E8" },
	{ "addl $-129, 4(%ebx)", "81 43 04 7F FF FF FF", "81 /0 id (-129 is not an imm8): ModRM 01 000 011; disp8 04; id FFFFFF7F" },
	{ "addb $1, %al", "04 01", "ADD AL,imm8 = 04 ib; the accumulator form is the shortest" },
	{ "addb %cl, %dl", "00 CA", "ADD r/m8,r8 = 00 /r; reg=cl(1) rm=dl(2)" },
	{ "addb (%eax), %dl", "02 10", "ADD r8,r/m8 = 02 /r; reg=dl(2) rm=(eax)" },
	{ "addw $1, %ax", "66 83 C0 01", "66 83 /0 ib; ModRM 11 000 000" },
	{ "addw $1000, %bx", "66 81 C3 E8 03", "66 81 /0 iw; ModRM 11 000 011" },
	{ "addw %cx, %dx", "66 01 CA", "66 01 /r; reg=cx(1) rm=dx(2)" },
	{ "addw (%eax), %dx", "66 03 10", "66 03 /r; reg=dx(2) rm=(eax)" },
	{ "orl %ecx, %edx", "09 CA", "OR r/m32,r32 = 09 /r; reg=ecx(1) rm=edx(2): ModRM 11 001 010" },
	{ "orl (%eax), %edx", "0B 10", "OR r32,r/m32 = 0B /r; reg=edx(2) rm=(eax): ModRM 00 010 000" },
	{ "orl %ecx, (%ebx)", "09 0B", "09 /r with a memory destination: ModRM 00 001 011" },
	{ "orl $1, %eax", "83 C8 01", "OR r/m32,imm8 = 83 /1 ib; ModRM 11 001 000" },
	{ "orl $1000, %esi", "81 CE E8 03 00 00", "81 /1 id; ModRM 11 001 110; 1000 = 03E8" },
	{ "orl $-129, 4(%ebx)", "81 4B 04 7F FF FF FF", "81 /1 id (-129 is not an imm8): ModRM 01 001 011; disp8 04; id FFFFFF7F" },
	{ "orb $1, %al", "0C 01", "OR AL,imm8 = 0C ib; the accumulator form is the shortest" },
	{ "orb %cl, %dl", "08 CA", "OR r/m8,r8 = 08 /r; reg=cl(1) rm=dl(2)" },
	{ "orb (%eax), %dl", "0A 10", "OR r8,r/m8 = 0A /r; reg=dl(2) rm=(eax)" },
	{ "orw $1, %ax", "66 83 C8 01", "66 83 /1 ib; ModRM 11 001 000" },
	{ "orw $1000, %bx", "66 81 CB E8 03", "66 81 /1 iw; ModRM 11 001 011" },
	{ "orw %cx, %dx", "66 09 CA", "66 09 /r; reg=cx(1) rm=dx(2)" },
	{ "orw (%eax), %dx", "66 0B 10", "66 0B /r; reg=dx(2) rm=(eax)" },
	{ "adcl %ecx, %edx", "11 CA", "ADC r/m32,r32 = 11 /r; reg=ecx(1) rm=edx(2): ModRM 11 001 010" },
	{ "adcl (%eax), %edx", "13 10", "ADC r32,r/m32 = 13 /r; reg=edx(2) rm=(eax): ModRM 00 010 000" },
	{ "adcl %ecx, (%ebx)", "11 0B", "11 /r with a memory destination: ModRM 00 001 011" },
	{ "adcl $1, %eax", "83 D0 01", "ADC r/m32,imm8 = 83 /2 ib; ModRM 11 010 000" },
	{ "adcl $1000, %esi", "81 D6 E8 03 00 00", "81 /2 id; ModRM 11 010 110; 1000 = 03E8" },
	{ "adcl $-129, 4(%ebx)", "81 53 04 7F FF FF FF", "81 /2 id (-129 is not an imm8): ModRM 01 010 011; disp8 04; id FFFFFF7F" },
	{ "adcb $1, %al", "14 01", "ADC AL,imm8 = 14 ib; the accumulator form is the shortest" },
	{ "adcb %cl, %dl", "10 CA", "ADC r/m8,r8 = 10 /r; reg=cl(1) rm=dl(2)" },
	{ "adcb (%eax), %dl", "12 10", "ADC r8,r/m8 = 12 /r; reg=dl(2) rm=(eax)" },
	{ "adcw $1, %ax", "66 83 D0 01", "66 83 /2 ib; ModRM 11 010 000" },
	{ "adcw $1000, %bx", "66 81 D3 E8 03", "66 81 /2 iw; ModRM 11 010 011" },
	{ "adcw %cx, %dx", "66 11 CA", "66 11 /r; reg=cx(1) rm=dx(2)" },
	{ "adcw (%eax), %dx", "66 13 10", "66 13 /r; reg=dx(2) rm=(eax)" },
	{ "sbbl %ecx, %edx", "19 CA", "SBB r/m32,r32 = 19 /r; reg=ecx(1) rm=edx(2): ModRM 11 001 010" },
	{ "sbbl (%eax), %edx", "1B 10", "SBB r32,r/m32 = 1B /r; reg=edx(2) rm=(eax): ModRM 00 010 000" },
	{ "sbbl %ecx, (%ebx)", "19 0B", "19 /r with a memory destination: ModRM 00 001 011" },
	{ "sbbl $1, %eax", "83 D8 01", "SBB r/m32,imm8 = 83 /3 ib; ModRM 11 011 000" },
	{ "sbbl $1000, %esi", "81 DE E8 03 00 00", "81 /3 id; ModRM 11 011 110; 1000 = 03E8" },
	{ "sbbl $-129, 4(%ebx)", "81 5B 04 7F FF FF FF", "81 /3 id (-129 is not an imm8): ModRM 01 011 011; disp8 04; id FFFFFF7F" },
	{ "sbbb $1, %al", "1C 01", "SBB AL,imm8 = 1C ib; the accumulator form is the shortest" },
	{ "sbbb %cl, %dl", "18 CA", "SBB r/m8,r8 = 18 /r; reg=cl(1) rm=dl(2)" },
	{ "sbbb (%eax), %dl", "1A 10", "SBB r8,r/m8 = 1A /r; reg=dl(2) rm=(eax)" },
	{ "sbbw $1, %ax", "66 83 D8 01", "66 83 /3 ib; ModRM 11 011 000" },
	{ "sbbw $1000, %bx", "66 81 DB E8 03", "66 81 /3 iw; ModRM 11 011 011" },
	{ "sbbw %cx, %dx", "66 19 CA", "66 19 /r; reg=cx(1) rm=dx(2)" },
	{ "sbbw (%eax), %dx", "66 1B 10", "66 1B /r; reg=dx(2) rm=(eax)" },
	{ "andl %ecx, %edx", "21 CA", "AND r/m32,r32 = 21 /r; reg=ecx(1) rm=edx(2): ModRM 11 001 010" },
	{ "andl (%eax), %edx", "23 10", "AND r32,r/m32 = 23 /r; reg=edx(2) rm=(eax): ModRM 00 010 000" },
	{ "andl %ecx, (%ebx)", "21 0B", "21 /r with a memory destination: ModRM 00 001 011" },
	{ "andl $1, %eax", "83 E0 01", "AND r/m32,imm8 = 83 /4 ib; ModRM 11 100 000" },
	{ "andl $1000, %esi", "81 E6 E8 03 00 00", "81 /4 id; ModRM 11 100 110; 1000 = 03E8" },
	{ "andl $-129, 4(%ebx)", "81 63 04 7F FF FF FF", "81 /4 id (-129 is not an imm8): ModRM 01 100 011; disp8 04; id FFFFFF7F" },
	{ "andb $1, %al", "24 01", "AND AL,imm8 = 24 ib; the accumulator form is the shortest" },
	{ "andb %cl, %dl", "20 CA", "AND r/m8,r8 = 20 /r; reg=cl(1) rm=dl(2)" },
	{ "andb (%eax), %dl", "22 10", "AND r8,r/m8 = 22 /r; reg=dl(2) rm=(eax)" },
	{ "andw $1, %ax", "66 83 E0 01", "66 83 /4 ib; ModRM 11 100 000" },
	{ "andw $1000, %bx", "66 81 E3 E8 03", "66 81 /4 iw; ModRM 11 100 011" },
	{ "andw %cx, %dx", "66 21 CA", "66 21 /r; reg=cx(1) rm=dx(2)" },
	{ "andw (%eax), %dx", "66 23 10", "66 23 /r; reg=dx(2) rm=(eax)" },
	{ "subl %ecx, %edx", "29 CA", "SUB r/m32,r32 = 29 /r; reg=ecx(1) rm=edx(2): ModRM 11 001 010" },
	{ "subl (%eax), %edx", "2B 10", "SUB r32,r/m32 = 2B /r; reg=edx(2) rm=(eax): ModRM 00 010 000" },
	{ "subl %ecx, (%ebx)", "29 0B", "29 /r with a memory destination: ModRM 00 001 011" },
	{ "subl $1, %eax", "83 E8 01", "SUB r/m32,imm8 = 83 /5 ib; ModRM 11 101 000" },
	{ "subl $1000, %esi", "81 EE E8 03 00 00", "81 /5 id; ModRM 11 101 110; 1000 = 03E8" },
	{ "subl $-129, 4(%ebx)", "81 6B 04 7F FF FF FF", "81 /5 id (-129 is not an imm8): ModRM 01 101 011; disp8 04; id FFFFFF7F" },
	{ "subb $1, %al", "2C 01", "SUB AL,imm8 = 2C ib; the accumulator form is the shortest" },
	{ "subb %cl, %dl", "28 CA", "SUB r/m8,r8 = 28 /r; reg=cl(1) rm=dl(2)" },
	{ "subb (%eax), %dl", "2A 10", "SUB r8,r/m8 = 2A /r; reg=dl(2) rm=(eax)" },
	{ "subw $1, %ax", "66 83 E8 01", "66 83 /5 ib; ModRM 11 101 000" },
	{ "subw $1000, %bx", "66 81 EB E8 03", "66 81 /5 iw; ModRM 11 101 011" },
	{ "subw %cx, %dx", "66 29 CA", "66 29 /r; reg=cx(1) rm=dx(2)" },
	{ "subw (%eax), %dx", "66 2B 10", "66 2B /r; reg=dx(2) rm=(eax)" },
	{ "xorl %ecx, %edx", "31 CA", "XOR r/m32,r32 = 31 /r; reg=ecx(1) rm=edx(2): ModRM 11 001 010" },
	{ "xorl (%eax), %edx", "33 10", "XOR r32,r/m32 = 33 /r; reg=edx(2) rm=(eax): ModRM 00 010 000" },
	{ "xorl %ecx, (%ebx)", "31 0B", "31 /r with a memory destination: ModRM 00 001 011" },
	{ "xorl $1, %eax", "83 F0 01", "XOR r/m32,imm8 = 83 /6 ib; ModRM 11 110 000" },
	{ "xorl $1000, %esi", "81 F6 E8 03 00 00", "81 /6 id; ModRM 11 110 110; 1000 = 03E8" },
	{ "xorl $-129, 4(%ebx)", "81 73 04 7F FF FF FF", "81 /6 id (-129 is not an imm8): ModRM 01 110 011; disp8 04; id FFFFFF7F" },
	{ "xorb $1, %al", "34 01", "XOR AL,imm8 = 34 ib; the accumulator form is the shortest" },
	{ "xorb %cl, %dl", "30 CA", "XOR r/m8,r8 = 30 /r; reg=cl(1) rm=dl(2)" },
	{ "xorb (%eax), %dl", "32 10", "XOR r8,r/m8 = 32 /r; reg=dl(2) rm=(eax)" },
	{ "xorw $1, %ax", "66 83 F0 01", "66 83 /6 ib; ModRM 11 110 000" },
	{ "xorw $1000, %bx", "66 81 F3 E8 03", "66 81 /6 iw; ModRM 11 110 011" },
	{ "xorw %cx, %dx", "66 31 CA", "66 31 /r; reg=cx(1) rm=dx(2)" },
	{ "xorw (%eax), %dx", "66 33 10", "66 33 /r; reg=dx(2) rm=(eax)" },
	{ "cmpl %ecx, %edx", "39 CA", "CMP r/m32,r32 = 39 /r; reg=ecx(1) rm=edx(2): ModRM 11 001 010" },
	{ "cmpl (%eax), %edx", "3B 10", "CMP r32,r/m32 = 3B /r; reg=edx(2) rm=(eax): ModRM 00 010 000" },
	{ "cmpl %ecx, (%ebx)", "39 0B", "39 /r with a memory destination: ModRM 00 001 011" },
	{ "cmpl $1, %eax", "83 F8 01", "CMP r/m32,imm8 = 83 /7 ib; ModRM 11 111 000" },
	{ "cmpl $1000, %esi", "81 FE E8 03 00 00", "81 /7 id; ModRM 11 111 110; 1000 = 03E8" },
	{ "cmpl $-129, 4(%ebx)", "81 7B 04 7F FF FF FF", "81 /7 id (-129 is not an imm8): ModRM 01 111 011; disp8 04; id FFFFFF7F" },
	{ "cmpb $1, %al", "3C 01", "CMP AL,imm8 = 3C ib; the accumulator form is the shortest" },
	{ "cmpb %cl, %dl", "38 CA", "CMP r/m8,r8 = 38 /r; reg=cl(1) rm=dl(2)" },
	{ "cmpb (%eax), %dl", "3A 10", "CMP r8,r/m8 = 3A /r; reg=dl(2) rm=(eax)" },
	{ "cmpw $1, %ax", "66 83 F8 01", "66 83 /7 ib; ModRM 11 111 000" },
	{ "cmpw $1000, %bx", "66 81 FB E8 03", "66 81 /7 iw; ModRM 11 111 011" },
	{ "cmpw %cx, %dx", "66 39 CA", "66 39 /r; reg=cx(1) rm=dx(2)" },
	{ "cmpw (%eax), %dx", "66 3B 10", "66 3B /r; reg=dx(2) rm=(eax)" },
};

/*
 * The one-operand arithmetic instructions, multiplication, division, test and exchange.
 */
static const struct i386_vector unary_vectors[] = {
	{ "incl %eax", "40", "INC r32 = 40+rd; eax is register 0" },
	{ "incl %ecx", "41", "INC r32 = 40+rd; ecx is register 1" },
	{ "incl %edi", "47", "INC r32 = 40+rd; edi is register 7" },
	{ "incl (%eax)", "FF 00", "ModRM 00 000 000" },
	{ "incl 4(%ebx)", "FF 43 04", "ModRM 01 000 011; disp8" },
	{ "incb %al", "FE C0", "INC r/m8 = FE /0" },
	{ "incb (%eax)", "FE 00", "ModRM 00 000 000" },
	{ "incw %ax", "66 40", "66 INC r16 = 40+rw" },
	{ "decl %eax", "48", "DEC r32 = 48+rd" },
	{ "decl %esi", "4E", "48 + 6: esi is register 6" },
	{ "decl (%eax)", "FF 08", "ModRM 00 001 000" },
	{ "decb %cl", "FE C9", "DEC r/m8 = FE /1; ModRM 11 001 001" },
	{ "decw %dx", "66 4A", "66 DEC r16 = 48+rw: 48 + 2" },
	{ "negl %eax", "F7 D8", "NEG r/m32 = F7 /3; ModRM 11 011 000" },
	{ "negl %edx", "F7 DA", "ModRM 11 011 010" },
	{ "negl (%eax)", "F7 18", "ModRM 00 011 000" },
	{ "negb %al", "F6 D8", "NEG r/m8 = F6 /3" },
	{ "negw %ax", "66 F7 D8", "66 F7 /3" },
	{ "notl %eax", "F7 D0", "NOT r/m32 = F7 /2; ModRM 11 010 000" },
	{ "notl %ebx", "F7 D3", "ModRM 11 010 011" },
	{ "notb %cl", "F6 D1", "NOT r/m8 = F6 /2; ModRM 11 010 001" },
	{ "notw %si", "66 F7 D6", "66 F7 /2; ModRM 11 010 110" },
	{ "mull %ecx", "F7 E1", "MUL r/m32 = F7 /4; ModRM 11 100 001" },
	{ "mull (%eax)", "F7 20", "ModRM 00 100 000" },
	{ "imull %ecx", "F7 E9", "IMUL r/m32 = F7 /5; ModRM 11 101 001" },
	{ "divl %ecx", "F7 F1", "DIV r/m32 = F7 /6; ModRM 11 110 001" },
	{ "divl (%esp)", "F7 34 24", "ModRM 00 110 100; SIB 24" },
	{ "idivl %ecx", "F7 F9", "IDIV r/m32 = F7 /7; ModRM 11 111 001" },
	{ "idivl 8(%ebp)", "F7 7D 08", "ModRM 01 111 101; disp8 08" },
	{ "cltd", "99", "CDQ = 99" },
	{ "imull %ecx, %eax", "0F AF C1", "IMUL r32,r/m32 = 0F AF /r; reg=eax rm=ecx(1)" },
	{ "imull (%ebx), %edx", "0F AF 13", "reg=edx(2) rm=(ebx): ModRM 00 010 011" },
	{ "imull $5, %ecx, %eax", "6B C1 05", "IMUL r32,r/m32,imm8 = 6B /r ib; reg=eax rm=ecx" },
	{ "imull $1000, %ecx, %eax", "69 C1 E8 03 00 00", "IMUL r32,r/m32,imm32 = 69 /r id; 1000 = 03E8" },
	{ "imull $-1, %ebx, %ebx", "6B DB FF", "reg=ebx rm=ebx: ModRM 11 011 011; imm8 FF" },
	{ "imull $128, %eax, %eax", "69 C0 80 00 00 00", "128 is not an imm8: 69 /r id" },
	{ "imull $127, 4(%esp), %edx", "6B 54 24 04 7F", "ModRM 01 010 100; SIB 24; disp8 04; imm8 7F" },
	{ "imulw %cx, %ax", "66 0F AF C1", "66 0F AF /r" },
	{ "imulw $3, %bx, %cx", "66 6B CB 03", "66 6B /r ib; reg=cx(1) rm=bx(3): ModRM 11 001 011" },
	{ "testl %ecx, %edx", "85 CA", "TEST = 85 /r; reg=ecx rm=edx" },
	{ "testl $255, %eax", "A9 FF 00 00 00", "TEST EAX,imm32 = A9 id" },
	{ "testl $1, (%eax)", "F7 00 01 00 00 00", "ModRM 00 000 000" },
	{ "testb %al, %al", "84 C0", "TEST r/m8,r8 = 84 /r" },
	{ "testb $1, %cl", "F6 C1 01", "TEST r/m8,imm8 = F6 /0 ib; ModRM 11 000 001" },
	{ "testb $128, (%ebx)", "F6 03 80", "ModRM 00 000 011; imm8 80" },
	{ "testw %ax, %ax", "66 85 C0", "66 85 /r" },
	{ "testw $1, %bx", "66 F7 C3 01 00", "66 F7 /0 iw; ModRM 11 000 011" },
	{ "xchgl %eax, %ebx", "93", "XCHG EAX,r32 = 90+rd; ebx is register 3" },
	{ "xchgl %ecx, (%edx)", "87 0A", "reg=ecx(1) rm=(edx): ModRM 00 001 010" },
	{ "xchgb %al, (%ebx)", "86 03", "XCHG r/m8,r8 = 86 /r" },
	{ "xchgw %ax, (%ebx)", "66 87 03", "66 87 /r" },
	{ "xchgl %ecx, %eax", "91", "90+rd with ecx(1); the accumulator may be either operand" },
	{ "xchgl %eax, %eax", "90", "90+rd with eax(0) is the one-byte nop" },
	{ "xchgl (%edx), %ecx", "87 0A", "the other operand order: same bytes as xchgl %ecx, (%edx)" },
	{ "xchgl 8(%ebp), %edx", "87 55 08", "87 /r; reg=edx(2) rm=8(ebp): ModRM 01 010 101; disp8 08" },
	{ "xchgb (%ebx), %al", "86 03", "86 /r; the other operand order" },
	{ "xchgb (%ebx), %cl", "86 0B", "86 /r; reg=cl(1) rm=(ebx): ModRM 00 001 011" },
	{ "xchgw (%ebx), %ax", "66 87 03", "66 87 /r; the other operand order" },
	{ "xchgb %ch, %dl", "86 D5", "XCHG r/m8,r8 = 86 /r; the second operand is the register field: reg=dl(2) rm=ch(5): ModRM 11 010 101" },
	{ "lock xchgl (%ebx), %eax", "F0 87 03", "LOCK F0, 87 /r; the memory operand first" },
	{ "lock xchgb (%ebx), %al", "F0 86 03", "LOCK F0, 86 /r" },
	{ "lock xchgw (%ebx), %ax", "66 F0 87 03", "operand-size prefix 66, then LOCK F0, then 87 /r" },
	{ "lock xchgl %ecx, (%edx)", "F0 87 0A", "LOCK F0, 87 /r; the memory operand last" },
};

/*
 * The shifts (by an immediate and by %cl) and the double-precision shifts.
 */
static const struct i386_vector shift_vectors[] = {
	{ "shll $1, %eax", "D1 E0", "SHL r/m32,1 = D1 /4; ModRM 11 100 000" },
	{ "shll $2, %ecx", "C1 E1 02", "ModRM 11 100 001" },
	{ "shrl $31, %eax", "C1 E8 1F", "SHR = C1 /5; ModRM 11 101 000" },
	{ "sarl $4, %edx", "C1 FA 04", "SAR = C1 /7; ModRM 11 111 010" },
	{ "sarl $1, %eax", "D1 F8", "SAR r/m32,1 = D1 /7; ModRM 11 111 000" },
	{ "shll %cl, %eax", "D3 E0", "SHL r/m32,CL = D3 /4" },
	{ "shrl %cl, %edx", "D3 EA", "D3 /5; ModRM 11 101 010" },
	{ "sarl %cl, %ebx", "D3 FB", "D3 /7; ModRM 11 111 011" },
	{ "shll $3, (%eax)", "C1 20 03", "ModRM 00 100 000; imm8 03" },
	{ "shll %cl, 4(%esp)", "D3 64 24 04", "ModRM 01 100 100; SIB 24; disp8 04" },
	{ "shlb $1, %al", "D0 E0", "SHL r/m8,1 = D0 /4" },
	{ "shrb %cl, %bl", "D2 EB", "SHR r/m8,CL = D2 /5; ModRM 11 101 011" },
	{ "sarb $7, (%eax)", "C0 38 07", "SAR = C0 /7; ModRM 00 111 000" },
	{ "shlw $1, %ax", "66 D1 E0", "66 D1 /4" },
	{ "shrw %cl, %dx", "66 D3 EA", "66 D3 /5" },
	{ "sarw $15, %cx", "66 C1 F9 0F", "66 C1 /7 ib; ModRM 11 111 001" },
	{ "shldl $4, %edx, %eax", "0F A4 D0 04", "SHLD r/m32,r32,imm8 = 0F A4 /r ib; reg=edx(2) rm=eax(0): ModRM 11 010 000" },
	{ "shrdl $4, %edx, %eax", "0F AC D0 04", "SHRD r/m32,r32,imm8 = 0F AC /r ib" },
	{ "shldl $31, %ebx, (%ecx)", "0F A4 19 1F", "reg=ebx(3) rm=(ecx): ModRM 00 011 001" },
	{ "shrdl $1, %esi, %edi", "0F AC F7 01", "reg=esi(6) rm=edi(7): ModRM 11 110 111" },
	{ "shld %cl, %edx, %eax", "0F A5 D0", "the bytes of GNU as --32" },
	{ "shld %edx, %eax", "0F A5 D0", "two-operand shld uses %cl implicitly" },
	{ "shldw %ax, %bx", "66 0F A5 C3", "two-operand shldw uses %cl implicitly" },
	{ "shld %eax, (%ebx)", "0F A5 03", "two-operand shld with memory destination" },
	{ "shrd %cl, %eax, (%ebx)", "0F AD 03", "the bytes of GNU as --32" },
	{ "shrd %eax, (%ebx)", "0F AD 03", "two-operand shrd uses %cl implicitly" },
	{ "shrdw %ax, %bx", "66 0F AD C3", "two-operand shrdw uses %cl implicitly" },
	{ "shrd %edx, %eax", "0F AD D0", "two-operand shrd register-to-register" },
	{ "shldw $3, %ax, %bx", "66 0F A4 C3 03", "the bytes of GNU as --32" },
	{ "shrdw %cl, %ax, %bx", "66 0F AD C3", "the bytes of GNU as --32" },
	{ "shld $5, %eax, %ebx", "0F A4 C3 05", "the bytes of GNU as --32" },
	{ "sal %eax", "D1 E0", "the bytes of GNU as --32" },
	{ "sal $2, %ecx", "C1 E1 02", "the bytes of GNU as --32" },
	{ "salb %cl, %al", "D2 E0", "the bytes of GNU as --32" },
	{ "salw $1, %bx", "66 D1 E3", "the bytes of GNU as --32" },
	{ "sall (%eax)", "D1 20", "the bytes of GNU as --32" },
	{ "bt $3, (%eax)", "0F BA 20 03", "the bytes of GNU as --32" },
	{ "btsl $3, (%eax)", "0F BA 28 03", "the bytes of GNU as --32" },
	{ "btr %ax, (%eax)", "66 0F B3 00", "the bytes of GNU as --32" },
	{ ".code16\nbt $3, (%eax)", "67 0F BA 20 03", "the bytes of GNU as --32" },
	{ ".code16\nbtc $3, %ax", "0F BA F8 03", "the bytes of GNU as --32" },
	{ ".code16\nshrd $3, %ax, %bx", "0F AC C3 03", "the bytes of GNU as --32" },
};

/*
 * The edges of each immediate width and the choice between the short and the long immediate form.
 */
static const struct i386_vector imm_vectors[] = {
	{ "addl $127, %eax", "83 C0 7F", "ADD r/m32,imm8 = 83 /0 ib; 127 is the largest imm8" },
	{ "addl $128, %eax", "05 80 00 00 00", "128 is not an imm8: ADD EAX,imm32 = 05 id" },
	{ "addl $-128, %eax", "83 C0 80", "the smallest imm8" },
	{ "addl $-129, %eax", "05 7F FF FF FF", "not an imm8: 05 id with FFFFFF7F" },
	{ "addl $0x7fffffff, %eax", "05 FF FF FF 7F", "the largest signed imm32" },
	{ "addl $-0x80000000, %eax", "05 00 00 00 80", "the smallest imm32" },
	{ "xorl $0x80000000, %eax", "35 00 00 00 80", "a 32-bit operation takes up to 2^32-1: XOR EAX,imm32 = 35 id" },
	{ "andl $0xffffffff, %eax", "83 E0 FF", "2^32-1 is -1 as 32 bits, which fits an imm8: 83 /4 ib" },
	{ "andl $0xfffffff0, %eax", "83 E0 F0", "the same value as -16: an imm8" },
	{ "cmpl $0, %eax", "83 F8 00", "CMP /7 ib" },
	{ "cmpl $-1, (%eax)", "83 38 FF", "ModRM 00 111 000" },
	{ "cmpl $100000, %ecx", "81 F9 A0 86 01 00", "100000 = 000186A0; ModRM 11 111 001" },
	{ "addw $127, %ax", "66 83 C0 7F", "66 83 /0 ib" },
	{ "addw $128, %ax", "66 05 80 00", "66 ADD AX,imm16 = 05 iw" },
	{ "addw $-1, %ax", "66 83 C0 FF", "-1 is an imm8" },
	{ "addw $0xffff, %ax", "66 83 C0 FF", "65535 is -1 as 16 bits: an imm8" },
	{ "andb $0xFF, %al", "24 FF", "AND AL,imm8 = 24 ib; 255 accepted for a byte operation" },
	{ "addb $-128, %al", "04 80", "ADD AL,imm8 = 04 ib" },
	{ "orb $128, (%ebx)", "80 0B 80", "OR /1: ModRM 00 001 011" },
	{ "shll $31, %eax", "C1 E0 1F", "the count byte" },
	{ "shll $255, %eax", "C1 E0 FF", "the count is taken as written" },
	{ "imull $1000, %ebx, %eax", "69 C3 E8 03 00 00", "reg=eax rm=ebx" },
	{ "movw $0xBFFF, %ax", "66 B8 FF BF", "a 16-bit operation takes 0..65535" },
	{ "pushl $1000", "68 E8 03 00 00", "68 id" },
};

/*
 * Push, pop, the instructions with no operand, calls and jumps through a register or memory, and bswap.
 */
static const struct i386_vector misc_vectors[] = {
	{ "pushl $0", "6A 00", "PUSH imm8 = 6A ib" },
	{ "pushl $127", "6A 7F", "the largest imm8" },
	{ "pushl $128", "68 80 00 00 00", "128 is not an imm8: PUSH imm32 = 68 id" },
	{ "pushl $-128", "6A 80", "the smallest imm8" },
	{ "pushl $-129", "68 7F FF FF FF", "imm32" },
	{ "pushl $0x12345678", "68 78 56 34 12", "68 id" },
	{ "pushl (%eax)", "FF 30", "PUSH r/m32 = FF /6; ModRM 00 110 000" },
	{ "pushl 8(%ebp)", "FF 75 08", "ModRM 01 110 101; disp8 08" },
	{ "pushl 4(%esp)", "FF 74 24 04", "ModRM 01 110 100; SIB 24; disp8 04" },
	{ "popl (%eax)", "8F 00", "POP r/m32 = 8F /0; ModRM 00 000 000" },
	{ "popl 4(%ebx)", "8F 43 04", "ModRM 01 000 011; disp8 04" },
	{ "popl %esp", "5C", "58+4" },
	{ "popcntl %ecx, %eax", "F3 0F B8 C1", "POPCNT r32,r/m32 = F3 0F B8 /r; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "popcntw 4(%ecx), %ax", "66 F3 0F B8 41 04", "the operand-size prefix comes before the F3" },
	{ "tzcntl (%ebx,%esi,4), %edi", "F3 0F BC 3C B3", "TZCNT = F3 0F BC /r; reg=edi(7): ModRM 00 111 100; SIB 10 110 011" },
	{ "tzcntw %cx, %ax", "66 F3 0F BC C1", "66 F3 0F BC /r" },
	{ "lzcntl (%ebx), %edi", "F3 0F BD 3B", "LZCNT = F3 0F BD /r; ModRM 00 111 011" },
	{ "lzcntw %cx, %ax", "66 F3 0F BD C1", "66 F3 0F BD /r" },
	{ ".code16\npopcntl %ecx, %eax\npopcntw %cx, %ax", "66 F3 0F B8 C1 F3 0F B8 C1", "in 16-bit code the prefix is that of the 32-bit form" },
	{ "popcntl %gs:(%ecx), %eax", "65 F3 0F B8 01", "the segment override comes before the F3" },
	{ "leave", "C9", "LEAVE = C9" },
	{ "nop", "90", "NOP = 90" },
	{ "hlt", "F4", "HLT = F4" },
	{ "sahf", "9E", "SAHF = 9E" },
	{ "ret $8", "C2 08 00", "RET imm16 = C2 iw" },
	{ "ret $0", "C2 00 00", "iw 0000" },
	{ "int $3", "CC", "INT3 = CC" },
	{ "int $128", "CD 80", "128 = 80" },
	{ "call *%eax", "FF D0", "CALL r/m32 = FF /2; ModRM 11 010 000" },
	{ "call *%ebx", "FF D3", "ModRM 11 010 011" },
	{ "call *(%eax)", "FF 10", "ModRM 00 010 000" },
	{ "call *8(%ebx)", "FF 53 08", "ModRM 01 010 011; disp8 08" },
	{ "jmp *%ecx", "FF E1", "JMP r/m32 = FF /4; ModRM 11 100 001" },
	{ "jmp *(%eax)", "FF 20", "ModRM 00 100 000" },
	{ "jmp *4(%esp)", "FF 64 24 04", "ModRM 01 100 100; SIB 24; disp8 04" },
	{ "bswapl %eax", "0F C8", "BSWAP r32 = 0F C8+rd" },
	{ "bswapl %ecx", "0F C9", "0F C8+1" },
	{ "bswapl %edi", "0F CF", "0F C8+7" },
};

/*
 * The string instructions with the operands they always use written, and the port instructions with the port in parentheses.
 *
 * Values referenced: [SDM2] Vol.2 MOVS, CMPS, LODS, STOS, SCAS, INS, OUTS, IN and OUT instruction pages, Opcode tables.
 */
static const struct i386_vector string_vectors[] = {
	{ "movsb (%esi), (%edi)", "A4", "A4 with its operands written" },
	{ "movsw %cs:(%esi), %es:(%edi)", "2E 66 A5", "2E, 66 A5: the override of the source; %es is no override" },
	{ "movsl %ds:(%esi), (%edi)", "A5", "%ds is the segment of the source without an override" },
	{ "movsl (%si), (%di)", "67 A5", "67 A5: 16-bit addresses" },
	{ "cmpsb (%edi), (%esi)", "A6", "A6: the destination first" },
	{ "cmpsl %es:(%edi), %fs:(%esi)", "64 A7", "64 A7" },
	{ "lodsb (%esi), %al", "AC", "AC" },
	{ "lodsl %gs:(%si), %eax", "65 67 AD", "65 67 AD" },
	{ "lodsw (%esi)", "66 AD", "66 AD: the accumulator left out" },
	{ "lods (%esi), %al", "AC", "the size from the accumulator" },
	{ "stosb %al, (%edi)", "AA", "AA" },
	{ "stosw %ax, %es:(%edi)", "66 AB", "66 AB" },
	{ "stosl (%edi)", "AB", "AB" },
	{ "stos %eax, (%edi)", "AB", "the size from the accumulator" },
	{ "scasb (%edi), %al", "AE", "AE" },
	{ "scas (%di), %ax", "67 66 AF", "67 66 AF" },
	{ "insb (%dx), (%edi)", "6C", "6C" },
	{ "insl %dx, %es:(%edi)", "6D", "6D" },
	{ "outsb (%esi), (%dx)", "6E", "6E" },
	{ "outsw %es:(%esi), %dx", "26 66 6F", "26 66 6F" },
	{ "inb (%dx), %al", "EC", "EC: the port in parentheses is no address" },
	{ "inw (%dx), %ax", "66 ED", "66 ED" },
	{ "inl (%dx), %eax", "ED", "ED" },
	{ "outb %al, (%dx)", "EE", "EE" },
	{ "outw %ax, (%dx)", "66 EF", "66 EF" },
	{ "outl %eax, (%dx)", "EF", "EF" },

	/* The accumulator of in and out may be left out; the size letter tells it. */
	{ "inb %dx", "EC", "IN AL,DX = EC" },
	{ "inw %dx", "66 ED", "66 ED" },
	{ "inl (%dx)", "ED", "ED" },
	{ "inb $0x60", "E4 60", "IN AL,imm8 = E4 ib" },
	{ "inw $1", "66 E5 01", "66 E5 ib" },
	{ "inl $255", "E5 FF", "E5 ib" },
	{ "outb %dx", "EE", "OUT DX,AL = EE" },
	{ "outw %dx", "66 EF", "66 EF" },
	{ "outl %dx", "EF", "EF" },
	{ "outb $0x80", "E6 80", "OUT imm8,AL = E6 ib" },
	{ "outw $1", "66 E7 01", "66 E7 ib" },
	{ "outl $1", "E7 01", "E7 ib" },
	{ ".code16\ninw %dx\ninl $1", "ED 66 E5 01", "in 16-bit code the operand-size prefix is that of the 32-bit form" },
};

/*
 * SETcc and CMOVcc with every condition code and every alias of the condition names.
 */
static const struct i386_vector condition_vectors[] = {
	{ "seto %al", "0F 90 C0", "SETcc r/m8 = 0F 90+cc /0; cc o = 0; ModRM 11 000 000" },
	{ "setno %al", "0F 91 C0", "SETcc r/m8 = 0F 90+cc /0; cc no = 1; ModRM 11 000 000" },
	{ "setb %al", "0F 92 C0", "SETcc r/m8 = 0F 90+cc /0; cc b = 2; ModRM 11 000 000" },
	{ "setae %al", "0F 93 C0", "SETcc r/m8 = 0F 90+cc /0; cc ae = 3; ModRM 11 000 000" },
	{ "sete %al", "0F 94 C0", "SETcc r/m8 = 0F 90+cc /0; cc e = 4; ModRM 11 000 000" },
	{ "setne %al", "0F 95 C0", "SETcc r/m8 = 0F 90+cc /0; cc ne = 5; ModRM 11 000 000" },
	{ "setbe %al", "0F 96 C0", "SETcc r/m8 = 0F 90+cc /0; cc be = 6; ModRM 11 000 000" },
	{ "seta %al", "0F 97 C0", "SETcc r/m8 = 0F 90+cc /0; cc a = 7; ModRM 11 000 000" },
	{ "sets %al", "0F 98 C0", "SETcc r/m8 = 0F 90+cc /0; cc s = 8; ModRM 11 000 000" },
	{ "setns %al", "0F 99 C0", "SETcc r/m8 = 0F 90+cc /0; cc ns = 9; ModRM 11 000 000" },
	{ "setp %al", "0F 9A C0", "SETcc r/m8 = 0F 90+cc /0; cc p = 10; ModRM 11 000 000" },
	{ "setnp %al", "0F 9B C0", "SETcc r/m8 = 0F 90+cc /0; cc np = 11; ModRM 11 000 000" },
	{ "setl %al", "0F 9C C0", "SETcc r/m8 = 0F 90+cc /0; cc l = 12; ModRM 11 000 000" },
	{ "setge %al", "0F 9D C0", "SETcc r/m8 = 0F 90+cc /0; cc ge = 13; ModRM 11 000 000" },
	{ "setle %al", "0F 9E C0", "SETcc r/m8 = 0F 90+cc /0; cc le = 14; ModRM 11 000 000" },
	{ "setg %al", "0F 9F C0", "SETcc r/m8 = 0F 90+cc /0; cc g = 15; ModRM 11 000 000" },
	{ "setc %al", "0F 92 C0", "SETcc r/m8 = 0F 90+cc /0; cc c = 2; ModRM 11 000 000" },
	{ "setnae %al", "0F 92 C0", "SETcc r/m8 = 0F 90+cc /0; cc nae = 2; ModRM 11 000 000" },
	{ "setnb %al", "0F 93 C0", "SETcc r/m8 = 0F 90+cc /0; cc nb = 3; ModRM 11 000 000" },
	{ "setnc %al", "0F 93 C0", "SETcc r/m8 = 0F 90+cc /0; cc nc = 3; ModRM 11 000 000" },
	{ "setz %al", "0F 94 C0", "SETcc r/m8 = 0F 90+cc /0; cc z = 4; ModRM 11 000 000" },
	{ "setnz %al", "0F 95 C0", "SETcc r/m8 = 0F 90+cc /0; cc nz = 5; ModRM 11 000 000" },
	{ "setna %al", "0F 96 C0", "SETcc r/m8 = 0F 90+cc /0; cc na = 6; ModRM 11 000 000" },
	{ "setnbe %al", "0F 97 C0", "SETcc r/m8 = 0F 90+cc /0; cc nbe = 7; ModRM 11 000 000" },
	{ "setpe %al", "0F 9A C0", "SETcc r/m8 = 0F 90+cc /0; cc pe = 10; ModRM 11 000 000" },
	{ "setpo %al", "0F 9B C0", "SETcc r/m8 = 0F 90+cc /0; cc po = 11; ModRM 11 000 000" },
	{ "setnge %al", "0F 9C C0", "SETcc r/m8 = 0F 90+cc /0; cc nge = 12; ModRM 11 000 000" },
	{ "setnl %al", "0F 9D C0", "SETcc r/m8 = 0F 90+cc /0; cc nl = 13; ModRM 11 000 000" },
	{ "setng %al", "0F 9E C0", "SETcc r/m8 = 0F 90+cc /0; cc ng = 14; ModRM 11 000 000" },
	{ "setnle %al", "0F 9F C0", "SETcc r/m8 = 0F 90+cc /0; cc nle = 15; ModRM 11 000 000" },
	{ "sete (%eax)", "0F 94 00", "SETcc with a memory operand: ModRM 00 000 000" },
	{ "setne 4(%ebx)", "0F 95 43 04", "ModRM 01 000 011; disp8 04" },
	{ "setl %ah", "0F 9C C4", "rm=ah(4): ModRM 11 000 100" },
	{ "setg %bh", "0F 9F C7", "rm=bh(7)" },
	{ "cmovol %ecx, %eax", "0F 40 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc o = 0; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovnol %ecx, %eax", "0F 41 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc no = 1; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovbl %ecx, %eax", "0F 42 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc b = 2; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovael %ecx, %eax", "0F 43 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc ae = 3; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovel %ecx, %eax", "0F 44 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc e = 4; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovnel %ecx, %eax", "0F 45 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc ne = 5; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovbel %ecx, %eax", "0F 46 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc be = 6; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmoval %ecx, %eax", "0F 47 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc a = 7; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovsl %ecx, %eax", "0F 48 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc s = 8; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovnsl %ecx, %eax", "0F 49 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc ns = 9; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovpl %ecx, %eax", "0F 4A C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc p = 10; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovnpl %ecx, %eax", "0F 4B C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc np = 11; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovll %ecx, %eax", "0F 4C C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc l = 12; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovgel %ecx, %eax", "0F 4D C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc ge = 13; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovlel %ecx, %eax", "0F 4E C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc le = 14; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovgl %ecx, %eax", "0F 4F C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc g = 15; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovcl %ecx, %eax", "0F 42 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc c = 2; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovnael %ecx, %eax", "0F 42 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc nae = 2; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovnbl %ecx, %eax", "0F 43 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc nb = 3; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovncl %ecx, %eax", "0F 43 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc nc = 3; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovzl %ecx, %eax", "0F 44 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc z = 4; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovnzl %ecx, %eax", "0F 45 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc nz = 5; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovnal %ecx, %eax", "0F 46 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc na = 6; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovnbel %ecx, %eax", "0F 47 C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc nbe = 7; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovpel %ecx, %eax", "0F 4A C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc pe = 10; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovpol %ecx, %eax", "0F 4B C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc po = 11; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovngel %ecx, %eax", "0F 4C C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc nge = 12; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovnll %ecx, %eax", "0F 4D C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc nl = 13; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovngl %ecx, %eax", "0F 4E C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc ng = 14; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovnlel %ecx, %eax", "0F 4F C1", "CMOVcc r32,r/m32 = 0F 40+cc /r; cc nle = 15; reg=eax rm=ecx: ModRM 11 000 001" },
	{ "cmovel (%ebx), %edx", "0F 44 13", "reg=edx(2) rm=(ebx): ModRM 00 010 011" },
	{ "cmovnel 8(%esp), %ecx", "0F 45 4C 24 08", "ModRM 01 001 100; SIB 24; disp8 08" },
	{ "cmovew %ax, %bx", "66 0F 44 D8", "the bytes of GNU as --32" },
	{ "cmovne %eax, %ebx", "0F 45 D8", "the bytes of GNU as --32" },
	{ "cmovl %eax, %ebx", "0F 4C D8", "the bytes of GNU as --32" },
	{ "cmovnl %ax, %bx", "66 0F 4D D8", "the bytes of GNU as --32" },
	{ "cmovll (%eax), %ecx", "0F 4C 08", "the bytes of GNU as --32" },
	{ "cmovnbew (%ebx), %dx", "66 0F 47 13", "the bytes of GNU as --32" },
	{ ".code16\ncmovg %eax, %ebx", "66 0F 4F D8", "the bytes of GNU as --32" },
};

/*
 * The LOCK prefix and its place among the prefixes, the exchange instructions, and the 486 and 586 instructions.
 */
static const struct i386_vector atomic_vectors[] = {
	{ "lock addl %eax, (%ebx)", "F0 01 03", "LOCK = F0 before ADD r/m32,r32 = 01 /r; ModRM 00 000 011" },
	{ "lock addl $1, (%ebx)", "F0 83 03 01", "F0 83 /0 ib; ModRM 00 000 011" },
	{ "lock subl $1, (%eax)", "F0 83 28 01", "83 /5: ModRM 00 101 000" },
	{ "lock andl %ecx, (%edx)", "F0 21 0A", "AND = 21 /r; reg=ecx rm=(edx): ModRM 00 001 010" },
	{ "lock orl $4, (%eax)", "F0 83 08 04", "OR = 83 /1: ModRM 00 001 000" },
	{ "lock xorl %eax, (%ebx)", "F0 31 03", "XOR = 31 /r" },
	{ "lock adcl %eax, (%ecx)", "F0 11 01", "ADC = 11 /r; ModRM 00 000 001" },
	{ "lock sbbl %eax, (%ecx)", "F0 19 01", "SBB = 19 /r" },
	{ "lock incl (%eax)", "F0 FF 00", "INC = FF /0" },
	{ "lock decl (%eax)", "F0 FF 08", "DEC = FF /1" },
	{ "lock negl (%eax)", "F0 F7 18", "NEG = F7 /3" },
	{ "lock notl (%eax)", "F0 F7 10", "NOT = F7 /2" },
	{ "lock xaddl %eax, (%ebx)", "F0 0F C1 03", "XADD r/m32,r32 = 0F C1 /r" },
	{ "lock xaddb %al, (%ebx)", "F0 0F C0 03", "XADD r/m8,r8 = 0F C0 /r" },
	{ "lock xaddw %ax, (%ebx)", "66 F0 0F C1 03", "the operand-size prefix comes before the LOCK prefix" },
	{ "lock cmpxchgl %ecx, (%ebx)", "F0 0F B1 0B", "CMPXCHG r/m32,r32 = 0F B1 /r; reg=ecx(1) rm=(ebx): ModRM 00 001 011" },
	{ "lock cmpxchgb %cl, (%ebx)", "F0 0F B0 0B", "CMPXCHG r/m8,r8 = 0F B0 /r" },
	{ "lock cmpxchgw %cx, (%ebx)", "66 F0 0F B1 0B", "the operand-size prefix, the LOCK prefix, 0F B1 /r" },
	{ "lock cmpxchg8b (%esi)", "F0 0F C7 0E", "CMPXCHG8B m64 = 0F C7 /1; ModRM 00 001 110" },
	{ "lock cmpxchg8b 8(%esp)", "F0 0F C7 4C 24 08", "ModRM 01 001 100; SIB 24; disp8 08" },
	{ "lock xchgl %eax, (%ebx)", "F0 87 03", "XCHG = 87 /r" },
	{ "xchgl %eax, (%ebx)", "87 03", "XCHG with a memory operand is locked by the hardware" },
	{ "xaddl %eax, (%ebx)", "0F C1 03", "XADD = 0F C1 /r" },
	{ "cmpxchgl %ecx, (%ebx)", "0F B1 0B", "CMPXCHG = 0F B1 /r" },
	{ "cmpxchg8b (%esi)", "0F C7 0E", "CMPXCHG8B" },
	{ "lock addl %eax, %gs:(%ebx)", "65 F0 01 03", "the segment override 65 comes first, then LOCK" },
	{ "lock addw %cx, %gs:(%eax)", "65 66 F0 01 08", "segment override, operand-size prefix, LOCK, 01 /r; reg=cx(1) rm=(eax)" },

	/* A prefix word that ends its statement is its byte, for the statement that follows. */
	{ "lock", "F0", "LOCK = F0" },
	{ "lock; cmpxchgl %ecx, (%edx)", "F0 0F B1 0A", "LOCK F0, then CMPXCHG = 0F B1 /r" },
	{ "data16 lock; incl (%eax)", "66 F0 FF 00", "the bytes in the order written" },
	{ "rep; movsb", "F3 A4", "REP = F3, then MOVSB = A4" },

	/* The instructions a repeat prefix may stand before. */
	{ "rep movsb", "F3 A4", "F3 A4" },
	{ "repne scasb", "F2 AE", "F2 AE" },
	{ "rep insb (%dx), %es:(%edi)", "F3 6C", "the operands of a string instruction are implied" },
	{ "rep nop", "F3 90", "PAUSE = F3 90" },
	{ "rep ret", "F3 C3", "a near return" },
	{ "repne ret", "F2 C3", "a near return" },
	{ "rep ret $4", "F3 C2 04 00", "a near return" },
};

/*
 * The %gs segment override (thread-local access).
 */
static const struct i386_vector gs_vectors[] = {
	{ "movl %gs:0, %eax", "65 A1 00 00 00 00", "segment override GS = 65; MOV EAX,moffs32 = A1 id: a bare absolute address uses the accumulator form" },
	{ "movl %gs:4, %ecx", "65 8B 0D 04 00 00 00", "reg=ecx(1): ModRM 00 001 101; disp32 4" },
	{ "movl %gs:(%eax), %edx", "65 8B 10", "ModRM 00 010 000" },
	{ "movl %eax, %gs:8", "65 A3 08 00 00 00", "A3 id: MOV moffs32,EAX" },
	{ "movl %gs:-4(%ebx), %eax", "65 8B 43 FC", "ModRM 01 000 011; disp8 FC" },
	{ "addl %gs:0, %eax", "65 03 05 00 00 00 00", "ADD r32,r/m32 = 03 /r" },
	{ "movl %gs:0x10(,%eax,4), %ecx", "65 8B 0C 85 10 00 00 00", "ModRM 00 001 100; SIB scale 4 index eax base 101 (none) = 10 000 101; disp32 10" },
	{ "movl %gs:(%esp), %eax", "65 8B 04 24", "ModRM 00 000 100; SIB 24" },
	{ "movw %gs:(%eax), %cx", "65 66 8B 08", "the segment override comes before the operand-size prefix: 65 66 8B /r; reg=cx(1) rm=(eax)" },
};

/*
 * The x87 instructions that have no register number loop: memory forms, loads, stores, comparisons and the control word.
 */
static const struct i386_vector x87_vectors[] = {
	{ "flds (%eax)", "D9 00", "FLD m32fp = D9 /0; ModRM 00 000 000" },
	{ "flds 8(%esp)", "D9 44 24 08", "ModRM 01 000 100; SIB 24; disp8 08" },
	{ "fldl (%eax)", "DD 00", "FLD m64fp = DD /0" },
	{ "fldl 4(%ebp)", "DD 45 04", "ModRM 01 000 101; disp8 04" },
	{ "fld %st(0)", "D9 C0", "FLD ST(i) = D9 C0+i" },
	{ "fld %st(1)", "D9 C1", "D9 C0+1" },
	{ "fld %st(7)", "D9 C7", "D9 C0+7" },
	{ "fld %st", "D9 C0", "%st is st(0)" },
	{ "fsts (%eax)", "D9 10", "FST m32fp = D9 /2; ModRM 00 010 000" },
	{ "fstl (%eax)", "DD 10", "FST m64fp = DD /2" },
	{ "fst %st(1)", "DD D1", "FST ST(i) = DD D0+i" },
	{ "fstps (%eax)", "D9 18", "FSTP m32fp = D9 /3; ModRM 00 011 000" },
	{ "fstpl (%eax)", "DD 18", "FSTP m64fp = DD /3" },
	{ "fstpl -8(%ebp)", "DD 5D F8", "ModRM 01 011 101; disp8 F8" },
	{ "fstp %st(0)", "DD D8", "FSTP ST(i) = DD D8+i" },
	{ "fstp %st(1)", "DD D9", "DD D8+1" },
	{ "filds (%eax)", "DF 00", "FILD m16int = DF /0" },
	{ "fildl (%eax)", "DB 00", "FILD m32int = DB /0" },
	{ "fildll (%eax)", "DF 28", "FILD m64int = DF /5; ModRM 00 101 000" },
	{ "fildll 4(%esp)", "DF 6C 24 04", "ModRM 01 101 100; SIB 24; disp8 04" },
	{ "fistps (%eax)", "DF 18", "FISTP m16int = DF /3" },
	{ "fistpl (%eax)", "DB 18", "FISTP m32int = DB /3" },
	{ "fistpll (%eax)", "DF 38", "FISTP m64int = DF /7; ModRM 00 111 000" },
	{ "fistpll -8(%ebp)", "DF 7D F8", "ModRM 01 111 101; disp8 F8" },
	{ "fchs", "D9 E0", "FCHS = D9 E0" },
	{ "fabs", "D9 E1", "FABS = D9 E1" },
	{ "fxch %st(1)", "D9 C9", "FXCH ST(i) = D9 C8+i" },
	{ "fxch", "D9 C9", "FXCH = D9 C9 (st(1))" },
	{ "fxch %st(3)", "D9 CB", "D9 C8+3" },
	{ "fldz", "D9 EE", "FLDZ = D9 EE" },
	{ "fld1", "D9 E8", "FLD1 = D9 E8" },
	{ "fcom %st(1)", "D8 D1", "FCOM ST(i) = D8 D0+i" },
	{ "fcom", "D8 D1", "FCOM = D8 D1" },
	{ "fcomp %st(2)", "D8 DA", "FCOMP ST(i) = D8 D8+i" },
	{ "fcomp", "D8 D9", "FCOMP = D8 D9" },
	{ "fcompp", "DE D9", "FCOMPP = DE D9" },
	{ "fucom %st(1)", "DD E1", "FUCOM ST(i) = DD E0+i" },
	{ "fucom", "DD E1", "FUCOM = DD E1" },
	{ "fucomp %st(1)", "DD E9", "FUCOMP ST(i) = DD E8+i" },
	{ "fucomp", "DD E9", "FUCOMP = DD E9" },
	{ "fucompp", "DA E9", "FUCOMPP = DA E9" },
	{ "fcomip %st(1), %st", "DF F1", "FCOMIP ST,ST(i) = DF F0+i" },
	{ "fucomip %st(1), %st", "DF E9", "FUCOMIP ST,ST(i) = DF E8+i" },
	{ "fucomip %st(2), %st", "DF EA", "DF E8+2" },
	{ "fnstsw %ax", "DF E0", "FNSTSW AX = DF E0" },
	{ "fnstsw (%eax)", "DD 38", "FNSTSW m2byte = DD /7; ModRM 00 111 000" },
	{ "fnstcw (%eax)", "D9 38", "FNSTCW m2byte = D9 /7" },
	{ "fnstcw -4(%ebp)", "D9 7D FC", "ModRM 01 111 101; disp8 FC" },
	{ "fldcw (%eax)", "D9 28", "FLDCW m2byte = D9 /5; ModRM 00 101 000" },
	{ "fldcw 4(%esp)", "D9 6C 24 04", "ModRM 01 101 100; SIB 24; disp8 04" },
	{ "fadds (%eax)", "D8 00", "FADD m32fp = D8 /0; ModRM 00 000 000" },
	{ "faddl (%eax)", "DC 00", "FADD m64fp = DC /0" },
	{ "fmuls (%eax)", "D8 08", "FMUL m32fp = D8 /1; ModRM 00 001 000" },
	{ "fmull (%eax)", "DC 08", "FMUL m64fp = DC /1" },
	{ "fsubs (%eax)", "D8 20", "FSUB m32fp = D8 /4; ModRM 00 100 000" },
	{ "fsubl (%eax)", "DC 20", "FSUB m64fp = DC /4" },
	{ "fsubrs (%eax)", "D8 28", "FSUBR m32fp = D8 /5; ModRM 00 101 000" },
	{ "fsubrl (%eax)", "DC 28", "FSUBR m64fp = DC /5" },
	{ "fdivs (%eax)", "D8 30", "FDIV m32fp = D8 /6; ModRM 00 110 000" },
	{ "fdivl (%eax)", "DC 30", "FDIV m64fp = DC /6" },
	{ "fdivrs (%eax)", "D8 38", "FDIVR m32fp = D8 /7; ModRM 00 111 000" },
	{ "fdivrl (%eax)", "DC 38", "FDIVR m64fp = DC /7" },
	{ "fadd %st(1), %st", "D8 C1", "FADD ST(0),ST(i) = D8 C0+i" },
	{ "fmul %st(1), %st", "D8 C9", "FMUL ST(0),ST(i) = D8 C8+i" },
	{ "fsub %st(1), %st", "D8 E1", "FSUB ST(0),ST(i) = D8 E0+i" },
	{ "fsubr %st(1), %st", "D8 E9", "FSUBR ST(0),ST(i) = D8 E8+i" },
	{ "fdiv %st(1), %st", "D8 F1", "FDIV ST(0),ST(i) = D8 F0+i" },
	{ "fdivr %st(1), %st", "D8 F9", "FDIVR ST(0),ST(i) = D8 F8+i" },
	{ "fadd %st, %st(1)", "DC C1", "FADD ST(i),ST(0) = DC C0+i" },
	{ "fmul %st, %st(1)", "DC C9", "FMUL ST(i),ST(0) = DC C8+i" },
	{ "fsub %st, %st(1)", "DC E1", "the GNU AT&T name fsub with a register destination is the opcode the manual lists as FSUBR ST(i),ST(0) = DC E0+i" },
	{ "fsubr %st, %st(1)", "DC E9", "the GNU name fsubr is the manual's FSUB ST(i),ST(0) = DC E8+i" },
	{ "fdiv %st, %st(1)", "DC F1", "the GNU name fdiv is the manual's FDIVR ST(i),ST(0) = DC F0+i" },
	{ "fdivr %st, %st(1)", "DC F9", "the GNU name fdivr is the manual's FDIV ST(i),ST(0) = DC F8+i" },
	{ "fsubr %st, %st(5)", "DC ED", "DC E8+5" },
	{ "fdivr %st, %st(2)", "DC FA", "DC F8+2" },
	{ "faddp %st, %st(1)", "DE C1", "FADDP ST(i),ST(0) = DE C0+i" },
	{ "faddp %st, %st(3)", "DE C3", "DE C0+3" },
	{ "fmulp %st, %st(1)", "DE C9", "FMULP = DE C8+i" },
	{ "fsubp %st, %st(1)", "DE E1", "the GNU name fsubp is the manual's FSUBRP ST(i),ST(0) = DE E0+i" },
	{ "fsubp %st, %st(2)", "DE E2", "DE E0+2" },
	{ "fsubrp %st, %st(1)", "DE E9", "the GNU name fsubrp is the manual's FSUBP ST(i),ST(0) = DE E8+i" },
	{ "fsubrp %st, %st(7)", "DE EF", "DE E8+7" },
	{ "fdivp %st, %st(1)", "DE F1", "the GNU name fdivp is the manual's FDIVRP ST(i),ST(0) = DE F0+i" },
	{ "fdivp %st, %st(3)", "DE F3", "DE F0+3" },
	{ "fdivrp %st, %st(1)", "DE F9", "the GNU name fdivrp is the manual's FDIVP ST(i),ST(0) = DE F8+i" },
	{ "faddp", "DE C1", "FADDP = DE C1" },
	{ "fmulp", "DE C9", "FMULP = DE C9" },
	{ "fsubp", "DE E1", "bare fsubp is fsubp %st, %st(1): the manual's FSUBRP = DE E1" },
	{ "fsubrp", "DE E9", "bare fsubrp: the manual's FSUBP = DE E9" },
	{ "fdivp", "DE F1", "bare fdivp: the manual's FDIVRP = DE F1" },
	{ "fdivrp", "DE F9", "bare fdivrp: the manual's FDIVP = DE F9" },
};

/*
 * The ModRM and SIB forms of a memory operand worked out one by one: the special bases, the displacement sizes and the index forms.
 */
static const struct i386_vector modrm_vectors[] = {
	{ "movl (%eax), %ebx", "8B 18", "mod 00 reg=ebx(3) rm=eax(0)" },
	{ "movl (%ecx), %ebx", "8B 19", "rm=ecx(1)" },
	{ "movl (%edx), %ebx", "8B 1A", "rm=edx(2)" },
	{ "movl (%ebx), %ebx", "8B 1B", "rm=ebx(3)" },
	{ "movl (%esp), %ebx", "8B 1C 24", "rm=100 announces a SIB byte: base esp, no index = 00 100 100" },
	{ "movl (%ebp), %ebx", "8B 5D 00", "mod 00 rm 101 would be a bare disp32, so ebp is mod 01 with disp8 0" },
	{ "movl (%esi), %ebx", "8B 1E", "rm=esi(6)" },
	{ "movl (%edi), %ebx", "8B 1F", "rm=edi(7)" },
	{ "movl 0(%ebp), %ebx", "8B 5D 00", "an explicit 0 on ebp is the same" },
	{ "movl 127(%ebx), %eax", "8B 43 7F", "the largest disp8" },
	{ "movl 128(%ebx), %eax", "8B 83 80 00 00 00", "128 does not fit disp8: mod 10, disp32" },
	{ "movl -128(%ebx), %eax", "8B 43 80", "the smallest disp8" },
	{ "movl -129(%ebx), %eax", "8B 83 7F FF FF FF", "disp32" },
	{ "movl 0x7fffffff(%ebx), %eax", "8B 83 FF FF FF 7F", "the largest signed disp32" },
	{ "movl -0x80000000(%ebx), %eax", "8B 83 00 00 00 80", "the smallest disp32" },
	{ "movl 0xffffffff(%ebx), %eax", "8B 43 FF", "an address wraps at 32 bits: 0xffffffff is -1, a disp8" },
	{ "movl 0xffffff80(%ebx), %eax", "8B 43 80", "2^32-128 is -128 modulo 2^32: the smallest disp8" },
	{ "movl 0xffffff7f(%ebx), %eax", "8B 83 7F FF FF FF", "2^32-129 is -129 modulo 2^32: disp32" },
	{ "movl 0x80000000(%ebx), %eax", "8B 83 00 00 00 80", "2^31 is -2^31 modulo 2^32: disp32" },
	{ "movl 127(%esp), %eax", "8B 44 24 7F", "mod 01 rm 100, SIB 24, disp8" },
	{ "movl 128(%esp), %eax", "8B 84 24 80 00 00 00", "mod 10 rm 100, SIB 24, disp32" },
	{ "movl -128(%esp), %eax", "8B 44 24 80", "disp8 80" },
	{ "movl 0(%esp), %eax", "8B 04 24", "an explicit 0 on esp: mod 00" },
	{ "movl -128(%ebp), %eax", "8B 45 80", "mod 01 rm 101, disp8 80" },
	{ "movl 128(%ebp), %eax", "8B 85 80 00 00 00", "mod 10 rm 101, disp32" },
	{ "movl (%eax,%ebx), %ecx", "8B 0C 18", "reg=ecx(1): ModRM 00 001 100; SIB scale 1 = 00, index ebx = 011, base eax = 000" },
	{ "movl (%eax,%ebx,2), %ecx", "8B 0C 58", "SIB 01 011 000" },
	{ "movl (%eax,%ebx,4), %ecx", "8B 0C 98", "SIB 10 011 000" },
	{ "movl (%eax,%ebx,8), %ecx", "8B 0C D8", "SIB 11 011 000" },
	{ "movl (%ebp,%ebx), %ecx", "8B 4C 1D 00", "base ebp with an index: mod 01 disp8 0; ModRM 01 001 100; SIB 00 011 101" },
	{ "movl (%esp,%ebx), %ecx", "8B 0C 1C", "base esp with an index: SIB 00 011 100" },
	{ "movl (%ebx,%ebp), %ecx", "8B 0C 2B", "ebp as an index is allowed: SIB 00 101 011" },
	{ "movl (%ebx,%esi,4), %ecx", "8B 0C B3", "SIB 10 110 011" },
	{ "movl (%edi,%edi,8), %ecx", "8B 0C FF", "SIB 11 111 111" },
	{ "movl 4(%ebp,%ecx,4), %eax", "8B 44 8D 04", "ModRM 01 000 100; SIB 10 001 101; disp8 04" },
	{ "movl 0(%ebp,%ecx,4), %eax", "8B 44 8D 00", "an explicit 0 on an ebp base keeps disp8" },
	{ "movl (,%eax,4), %ecx", "8B 0C 85 00 00 00 00", "no base: mod 00 rm 100, SIB 10 000 101 (base 101 = none), disp32 0" },
	{ "movl 8(,%ebx,2), %ecx", "8B 0C 5D 08 00 00 00", "SIB 01 011 101; disp32 8 (never disp8 without a base)" },
	{ "movl -4(,%esi,8), %ecx", "8B 0C F5 FC FF FF FF", "SIB 11 110 101; disp32 FFFFFFFC" },
	{ "movl (,%eax), %ecx", "8B 0C 05 00 00 00 00", "scale 1: SIB 00 000 101" },
	{ "movl 0x1000, %eax", "A1 00 10 00 00", "an absolute address into eax: A1 id" },
	{ "movl 0, %ecx", "8B 0D 00 00 00 00", "reg=ecx: ModRM 00 001 101" },
	{ "movl 0xffffffff, %eax", "A1 FF FF FF FF", "the highest 32-bit address" },
	{ "movl %eax, 0x1234", "A3 34 12 00 00", "A3 id with the address 0x1234" },
	{ "addl $1, 0x2000", "83 05 00 20 00 00 01", "83 /0 ib: ModRM 00 000 101; disp32 then imm8" },
};

/*
 * Instructions whose fields hold symbols: the bytes, and the relocations that fill them.
 */
static const struct i386_reloc_vector reloc_vectors[] = {
	{ "call foo", "E8 00 00 00 00", 1, { { 2, 1, -4, "foo" }, { 0, 0, 0, NULL } }, "CALL rel32 = E8 cd; R_386_PC32 (2) at the field, addend -4: the field is 4 bytes before the end" },
	{ "call foo+16", "E8 00 00 00 00", 1, { { 2, 1, 12, "foo" }, { 0, 0, 0, NULL } }, "addend 16-4" },
	{ "call foo-8", "E8 00 00 00 00", 1, { { 2, 1, -12, "foo" }, { 0, 0, 0, NULL } }, "addend -8-4" },
	{ "call foo@PLT", "E8 00 00 00 00", 1, { { 4, 1, -4, "foo" }, { 0, 0, 0, NULL } }, "@PLT makes R_386_PLT32 (4)" },
	{ "call foo@plt", "E8 00 00 00 00", 1, { { 4, 1, -4, "foo" }, { 0, 0, 0, NULL } }, "the modifier name is read in either case" },
	{ "jmp foo", "E9 00 00 00 00", 1, { { 2, 1, -4, "foo" }, { 0, 0, 0, NULL } }, "JMP rel32 = E9 cd" },
	{ "jmp foo@PLT", "E9 00 00 00 00", 1, { { 4, 1, -4, "foo" }, { 0, 0, 0, NULL } }, "PLT32" },
	{ "jne foo", "0F 85 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc ne = 5" },
	{ "je foo", "0F 84 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "cc e = 4" },
	{ "jg foo", "0F 8F 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "cc g = 15" },
	{ "jne foo@PLT", "0F 85 00 00 00 00", 1, { { 4, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "@PLT makes it PLT32" },
	{ "call *foo@GOT(%ebx)", "FF 93 00 00 00 00", 1, { { 3, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "FF /2: ModRM 10 010 011; disp32 with R_386_GOT32 (3)" },
	{ "movl $foo, %eax", "B8 00 00 00 00", 1, { { 1, 1, 0, "foo" }, { 0, 0, 0, NULL } }, "MOV r32,imm32 = B8+rd id; R_386_32 (1) at the field" },
	{ "movl $foo+8, %eax", "B8 00 00 00 00", 1, { { 1, 1, 8, "foo" }, { 0, 0, 0, NULL } }, "addend 8" },
	{ "movl $foo-4, %eax", "B8 00 00 00 00", 1, { { 1, 1, -4, "foo" }, { 0, 0, 0, NULL } }, "addend -4" },
	{ "movl $foo, %edi", "BF 00 00 00 00", 1, { { 1, 1, 0, "foo" }, { 0, 0, 0, NULL } }, "B8+7" },
	{ "movl $foo, (%eax)", "C7 00 00 00 00 00", 1, { { 1, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "C7 /0 id: ModRM 00 000 000; field at 2" },
	{ "movl $foo, 4(%ebx)", "C7 43 04 00 00 00 00", 1, { { 1, 3, 0, "foo" }, { 0, 0, 0, NULL } }, "ModRM 01 000 011; disp8; field at 3" },
	{ "pushl $foo", "68 00 00 00 00", 1, { { 1, 1, 0, "foo" }, { 0, 0, 0, NULL } }, "PUSH imm32 = 68 id" },
	{ "addl $foo, %eax", "81 C0 00 00 00 00", 1, { { 1, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "a symbol is never an imm8: 81 /0 id" },
	{ "cmpl $foo, %ecx", "81 F9 00 00 00 00", 1, { { 1, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "81 /7 id; ModRM 11 111 001" },
	{ "movl foo, %eax", "A1 00 00 00 00", 1, { { 1, 1, 0, "foo" }, { 0, 0, 0, NULL } }, "MOV EAX,moffs32 = A1 id: R_386_32 at 1" },
	{ "movl %eax, foo", "A3 00 00 00 00", 1, { { 1, 1, 0, "foo" }, { 0, 0, 0, NULL } }, "A3 id; same" },
	{ "movl foo+4, %eax", "A1 00 00 00 00", 1, { { 1, 1, 4, "foo" }, { 0, 0, 0, NULL } }, "addend 4" },
	{ "movl foo(%ebx), %eax", "8B 83 00 00 00 00", 1, { { 1, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "a symbol is always disp32: ModRM 10 000 011" },
	{ "movl foo(%esp), %eax", "8B 84 24 00 00 00 00", 1, { { 1, 3, 0, "foo" }, { 0, 0, 0, NULL } }, "ModRM 10 000 100; SIB 24; disp32 at 3" },
	{ "movl foo(,%eax,4), %ecx", "8B 0C 85 00 00 00 00", 1, { { 1, 3, 0, "foo" }, { 0, 0, 0, NULL } }, "ModRM 00 001 100; SIB 10 000 101; disp32 at 3" },
	{ "movl foo@GOT(%ebx), %eax", "8B 83 00 00 00 00", 1, { { 3, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "R_386_GOT32 (3) in the disp32" },
	{ "leal foo@GOTOFF(%ebx), %eax", "8D 83 00 00 00 00", 1, { { 9, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "LEA = 8D /r; R_386_GOTOFF (9)" },
	{ "movl foo@GOTOFF(%ebx), %eax", "8B 83 00 00 00 00", 1, { { 9, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "GOTOFF in a load" },
	{ "movl $foo@GOTOFF, %eax", "B8 00 00 00 00", 1, { { 9, 1, 0, "foo" }, { 0, 0, 0, NULL } }, "GOTOFF in an immediate" },
	{ "addl $foo, bar", "81 05 00 00 00 00 00 00 00 00", 2, { { 1, 2, 0, "bar" }, { 1, 6, 0, "foo" } }, "81 /0 id with a bare disp32: ModRM 00 000 101; the displacement is first, then the immediate" },
	{ "cmpl $foo, bar", "81 3D 00 00 00 00 00 00 00 00", 2, { { 1, 2, 0, "bar" }, { 1, 6, 0, "foo" } }, "81 /7: ModRM 00 111 101" },
	{ "movl $foo, bar+4", "C7 05 00 00 00 00 00 00 00 00", 2, { { 1, 2, 4, "bar" }, { 1, 6, 0, "foo" } }, "C7 /0 id: ModRM 00 000 101" },
	{ "addl $_GLOBAL_OFFSET_TABLE_, %ebx", "81 C3 00 00 00 00", 1, { { 10, 2, 2, "_GLOBAL_OFFSET_TABLE_" }, { 0, 0, 0, NULL } }, "ADD r/m32,imm32 = 81 /0 id: ModRM 11 000 011; R_386_GOTPC (10): GOT + A - P with P the field, so A is the 2 bytes from the start of the instruction to the field" },
	{ "movl $_GLOBAL_OFFSET_TABLE_, %ebx", "BB 00 00 00 00", 1, { { 10, 1, 1, "_GLOBAL_OFFSET_TABLE_" }, { 0, 0, 0, NULL } }, "B8+3; the field is 1 byte from the start: A = 1" },
	{ "addl $_GLOBAL_OFFSET_TABLE_+8, %ebx", "81 C3 00 00 00 00", 1, { { 10, 2, 10, "_GLOBAL_OFFSET_TABLE_" }, { 0, 0, 0, NULL } }, "the expression's constant 8 plus the 2 bytes from the start of the instruction to the field" },
	{ "addl $_GLOBAL_OFFSET_TABLE_-4, %ebx", "81 C3 00 00 00 00", 1, { { 10, 2, -2, "_GLOBAL_OFFSET_TABLE_" }, { 0, 0, 0, NULL } }, "-4 + 2" },
	{ "nop\naddl $_GLOBAL_OFFSET_TABLE_, %ebx", "90 81 C3 00 00 00 00", 1, { { 10, 3, 2, "_GLOBAL_OFFSET_TABLE_" }, { 0, 0, 0, NULL } }, "the instruction is 1 byte into the section: the field is at 3 but the distance from the start of the instruction is still 2" },
	{ "foo: movl $_GLOBAL_OFFSET_TABLE_-foo, %eax", "B8 00 00 00 00", 1, { { 2, 1, 1, "_GLOBAL_OFFSET_TABLE_" }, { 0, 0, 0, NULL } }, "a difference with a label of this section is a PC-relative relocation whose addend is the distance from the label to the field (1), not R_386_GOTPC" },
	{ "addl $foo+(2), %ebx", "81 C3 00 00 00 00", 1, { { 1, 2, 2, "foo" }, { 0, 0, 0, NULL } }, "only the symbol of the global offset table gets R_386_GOTPC: any other symbol stays R_386_32 with the addend as written" },
	{ "movl %gs:0, %eax\nleal foo@ntpoff(%eax), %eax", "65 A1 00 00 00 00 8D 80 00 00 00 00", 1, { { 17, 8, 0, "foo" }, { 0, 0, 0, NULL } }, "the TLS local-exec sequence: the thread pointer is 65 A1 id with the address 0, LEA = 8D /r, ModRM 10 000 000, R_386_TLS_LE (17) at the disp32" },
	{ "leal foo@ntpoff(%eax), %eax", "8D 80 00 00 00 00", 1, { { 17, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "R_386_TLS_LE" },
	{ "movl $foo@ntpoff, %eax", "B8 00 00 00 00", 1, { { 17, 1, 0, "foo" }, { 0, 0, 0, NULL } }, "an immediate may carry @ntpoff too" },
	{ "movl foo@indntpoff, %ecx", "8B 0D 00 00 00 00", 1, { { 15, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "MOV r32,r/m32 = 8B /r; a bare disp32 is ModRM 00 001 101 (reg=ecx(1)), not the A1 form; R_386_TLS_IE (15), the absolute address of the slot" },
	{ "movl foo@indntpoff, %eax", "A1 00 00 00 00", 1, { { 15, 1, 0, "foo" }, { 0, 0, 0, NULL } }, "into eax the accumulator form A1 id is used with the modifier too" },
	{ "movl foo@indntpoff+4, %edx", "8B 15 00 00 00 00", 1, { { 15, 2, 4, "foo" }, { 0, 0, 0, NULL } }, "ModRM 00 010 101; addend 4" },
	{ "addl foo@indntpoff, %edx", "03 15 00 00 00 00", 1, { { 15, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "ADD r32,r/m32 = 03 /r; ModRM 00 010 101" },
	{ "movl foo@indntpoff, %ecx\nmovl %gs:0, %edx\naddl %ecx, %edx", "8B 0D 00 00 00 00 65 8B 15 00 00 00 00 01 CA", 1, { { 15, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "the TLS initial-exec sequence: the slot's offset into ecx, the thread pointer (65 8B /r with a bare disp32 0) into edx, then ADD r/m32,r32 = 01 /r with reg=ecx(1) rm=edx(2): ModRM 11 001 010" },
	{ "movl foo@gotntpoff(%ebx), %eax", "8B 83 00 00 00 00", 1, { { 16, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "R_386_TLS_GOTIE (16)" },
	{ "addl foo@gotntpoff(%ebx), %eax", "03 83 00 00 00 00", 1, { { 16, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "ADD r32,r/m32 = 03 /r" },
	{ "leal foo@tlsgd(,%ebx,1), %eax", "8D 04 1D 00 00 00 00", 1, { { 18, 3, 0, "foo" }, { 0, 0, 0, NULL } }, "ModRM 00 000 100; SIB 00 011 101 (index ebx, no base); R_386_TLS_GD (18)" },
	{ "leal foo@tlsgd(,%ebx,1), %eax\ncall ___tls_get_addr@PLT", "8D 04 1D 00 00 00 00 E8 00 00 00 00", 2, { { 18, 3, 0, "foo" }, { 4, 8, -4, "___tls_get_addr" } }, "the general-dynamic sequence of the compiler: the lea (8D 04 1D, the field at 3 is R_386_TLS_GD (18)), then CALL rel32 = E8 whose field at 8 is R_386_PLT32 (4) with addend -4 against the undefined ___tls_get_addr, 5 bytes after the first field" },
	{ "movl $foo@dtpoff, %edx", "BA 00 00 00 00", 1, { { 32, 1, 0, "foo" }, { 0, 0, 0, NULL } }, "R_386_TLS_LDO_32 (32)" },
	{ "leal foo@dtpoff(%eax), %edx", "8D 90 00 00 00 00", 1, { { 32, 2, 0, "foo" }, { 0, 0, 0, NULL } }, "ModRM 10 010 000" },
	{ ".long foo", "00 00 00 00", 1, { { 1, 0, 0, "foo" }, { 0, 0, 0, NULL } }, "a 4-byte data field: R_386_32" },
	{ ".long foo+12", "00 00 00 00", 1, { { 1, 0, 12, "foo" }, { 0, 0, 0, NULL } }, "addend 12" },
	{ ".short foo", "00 00", 1, { { 20, 0, 0, "foo" }, { 0, 0, 0, NULL } }, "R_386_16 (20)" },
	{ ".byte foo", "00", 1, { { 22, 0, 0, "foo" }, { 0, 0, 0, NULL } }, "R_386_8 (22)" },
	{ ".long foo@GOTOFF", "00 00 00 00", 1, { { 9, 0, 0, "foo" }, { 0, 0, 0, NULL } }, "R_386_GOTOFF (9) in data" },
	{ ".code64\nmovl $foo, %ebx\nmovq $foo, %rax", "BB 00 00 00 00 48 C7 C0 00 00 00 00", 2, { { 1, 1, 0, "foo" }, { 1, 8, 0, "foo" } }, "64-bit code is the x86_64 encoder's: BB+3 id, then REX.W C7 /0 id; R_X86_64_32 and 32S both become R_386_32 (1) (LLVM writes the same)" },
	{ ".code64\nmovq foo(%rip), %rax\ncall foo", "48 8B 05 00 00 00 00 E8 00 00 00 00", 2, { { 2, 3, -4, "foo" }, { 4, 8, -4, "foo" } }, "REX.W 8B /r with ModRM 00 000 101 (RIP-relative): R_386_PC32 (2); the call's PLT32 is R_386_PLT32 (4) (LLVM writes the same)" },
	{ ".code64\nincl %eax\n.code32\nincl %eax\n.code16\nincw %ax", "FF C0 40 40", 0, { { 0, 0, 0, NULL }, { 0, 0, 0, NULL } }, "FF /0 in 64-bit code, where 40 is REX; 40 in 32-bit and 16-bit code" },
	{ ".code64\n1: jmp 1b\n.code32\n2: jmp 2b", "E9 FB FF FF FF EB FE", 0, { { 0, 0, 0, NULL }, { 0, 0, 0, NULL } }, "a jump in 64-bit code is rel32; back in 32-bit code the relaxation still makes it rel8" },
};

/*
 * Every conditional jump to a symbol: the relocation of a rel32 field after the two opcode bytes.
 */
static const struct i386_reloc_vector jcc_reloc_vectors[] = {
	{ "jo foo", "0F 80 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc o = 0; PC32 at the field, addend -4" },
	{ "jno foo", "0F 81 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc no = 1; PC32 at the field, addend -4" },
	{ "jb foo", "0F 82 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc b = 2; PC32 at the field, addend -4" },
	{ "jae foo", "0F 83 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc ae = 3; PC32 at the field, addend -4" },
	{ "je foo", "0F 84 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc e = 4; PC32 at the field, addend -4" },
	{ "jne foo", "0F 85 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc ne = 5; PC32 at the field, addend -4" },
	{ "jbe foo", "0F 86 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc be = 6; PC32 at the field, addend -4" },
	{ "ja foo", "0F 87 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc a = 7; PC32 at the field, addend -4" },
	{ "js foo", "0F 88 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc s = 8; PC32 at the field, addend -4" },
	{ "jns foo", "0F 89 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc ns = 9; PC32 at the field, addend -4" },
	{ "jp foo", "0F 8A 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc p = 10; PC32 at the field, addend -4" },
	{ "jnp foo", "0F 8B 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc np = 11; PC32 at the field, addend -4" },
	{ "jl foo", "0F 8C 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc l = 12; PC32 at the field, addend -4" },
	{ "jge foo", "0F 8D 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc ge = 13; PC32 at the field, addend -4" },
	{ "jle foo", "0F 8E 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc le = 14; PC32 at the field, addend -4" },
	{ "jg foo", "0F 8F 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc g = 15; PC32 at the field, addend -4" },
	{ "jc foo", "0F 82 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc c = 2; PC32 at the field, addend -4" },
	{ "jnae foo", "0F 82 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc nae = 2; PC32 at the field, addend -4" },
	{ "jnb foo", "0F 83 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc nb = 3; PC32 at the field, addend -4" },
	{ "jnc foo", "0F 83 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc nc = 3; PC32 at the field, addend -4" },
	{ "jz foo", "0F 84 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc z = 4; PC32 at the field, addend -4" },
	{ "jnz foo", "0F 85 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc nz = 5; PC32 at the field, addend -4" },
	{ "jna foo", "0F 86 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc na = 6; PC32 at the field, addend -4" },
	{ "jnbe foo", "0F 87 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc nbe = 7; PC32 at the field, addend -4" },
	{ "jpe foo", "0F 8A 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc pe = 10; PC32 at the field, addend -4" },
	{ "jpo foo", "0F 8B 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc po = 11; PC32 at the field, addend -4" },
	{ "jnge foo", "0F 8C 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc nge = 12; PC32 at the field, addend -4" },
	{ "jnl foo", "0F 8D 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc nl = 13; PC32 at the field, addend -4" },
	{ "jng foo", "0F 8E 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc ng = 14; PC32 at the field, addend -4" },
	{ "jnle foo", "0F 8F 00 00 00 00", 1, { { 2, 2, -4, "foo" }, { 0, 0, 0, NULL } }, "Jcc rel32 = 0F 80+cc cd; cc nle = 15; PC32 at the field, addend -4" },
};

/*
 * The cases of the fixup writer: the range of each field and the types left to the linker.
 *
 * Values referenced: [I386ABI] 3.3.1 Table 3.6 (the field and calculation of each type).
 */
static const struct fixup_case fixup_cases[] = {
	{ 1, 4, 0, 0, "00 00 00 00" }, { 1, 4, -1, 0, "FF FF FF FF" }, { 1, 4, 4294967295, 0, "FF FF FF FF" },
	{ 1, 4, 305419896, 0, "78 56 34 12" }, { 1, 4, -2147483648, 0, "00 00 00 80" },
	{ 1, 4, 4294967296, -1, NULL }, { 1, 4, -2147483649, -1, NULL },
	{ 2, 4, -4, 0, "FC FF FF FF" }, { 2, 4, 2147483647, 0, "FF FF FF 7F" }, { 2, 4, -2147483648, 0, "00 00 00 80" },
	{ 2, 4, 2147483648, 0, "00 00 00 80" }, { 2, 4, -2147483649, 0, "FF FF FF 7F" }, { 2, 4, 4294967296, 0, "00 00 00 00" },
	{ 4, 4, -4, 0, "FC FF FF FF" }, { 4, 4, 2147483647, 0, "FF FF FF 7F" }, { 4, 4, 2147483648, 0, "00 00 00 80" },
	{ 20, 2, 65535, 0, "FF FF" }, { 20, 2, -32768, 0, "00 80" }, { 20, 2, 65536, -1, NULL }, { 20, 2, -32769, -1, NULL },
	{ 21, 2, 32767, 0, "FF 7F" }, { 21, 2, -32768, 0, "00 80" }, { 21, 2, 32768, -1, NULL }, { 21, 2, -32769, -1, NULL },
	{ 22, 1, 255, 0, "FF" }, { 22, 1, -128, 0, "80" }, { 22, 1, 256, -1, NULL }, { 22, 1, -129, -1, NULL },
	{ 23, 1, 127, 0, "7F" }, { 23, 1, -128, 0, "80" }, { 23, 1, 128, -1, NULL }, { 23, 1, -129, -1, NULL },
	{ 3, 4, -4, 1, NULL }, { 9, 4, -4, 1, NULL }, { 10, 4, -4, 1, NULL },
	{ 15, 4, 0, 1, NULL }, { 16, 4, 0, 1, NULL }, { 17, 4, 0, 1, NULL }, { 18, 4, 0, 1, NULL }, { 32, 4, 0, 1, NULL },
	{ 0, 4, 0, -1, NULL }, { 5, 4, 0, -1, NULL }, { 6, 4, 0, -1, NULL }, { 7, 4, 0, -1, NULL },
	{ 8, 4, 0, -1, NULL }, { 14, 4, 0, -1, NULL }, { 35, 4, 0, -1, NULL }, { 100, 4, 0, -1, NULL },
	{ 1, 2, 0, -1, NULL }, { 1, 1, 0, -1, NULL }, { 2, 2, 0, -1, NULL }, { 23, 4, 0, -1, NULL }, { 20, 4, 0, -1, NULL }
};

/*
 * The texts every one of which the assembler must refuse, each for the reason named in the comment above its group.
 */
static const char *const rejected_texts[] = {
	/* An unknown mnemonic or condition. */
	"foo %eax", "setfoo %al", "jfoo bar", "cmovfool %eax, %ebx", "cmovex %eax, %ebx", "cmoveq %eax, %ebx", "lockk addl $1, (%eax)", "fild (%eax)", "fldt (%eax)",
	"addq %eax, %ebx", "movq %eax, %ebx", "movsbq %al, %eax",

	/* An operand of the wrong kind or size for every form of the mnemonic. */
	"movl %al, %eax", "movb %eax, %al", "movw %eax, %ax", "movl $1, $2", "movl (%eax), (%ebx)", "movl %eax", "movl",
	"movzbl %ax, %ecx", "movzwl %al, %ecx", "movsbl %eax, %ecx", "movb %ah, %ax", "movw %ah, %ax", "addl %ax, %eax",
	"setl %eax", "leal %eax, %ebx", "leal (%eax)", "pushl %ax", "pushl %al", "popl $1",
	"imull $1, %eax, %ebx, %ecx", "movl %eax, %ebx, %ecx", "shll $1", "shll %eax, %ebx",
	"shll %ch, %eax", "shll %cx, %eax", "fnstsw %al", "fnstsw %eax", "testl (%eax), %eax", "cmovel %eax, (%ebx)",
	"bswapw %ax", "bswapl (%eax)", "movl %eax, %st", "int %al", "ret %eax",

	/* A register that does not exist in 32-bit code, or one that does not exist. */
	"movl %rax, %ebx", "movl %eax, %rbx", "movl %r8d, %eax", "movb %sil, %al", "movb %al, %dil", "movl %rip, %eax",
	"movl %foo, %eax", "movl %RAX, %ebx",
	"movl %xmm0, %eax", "movl %st(0), %eax",

	/* A memory operand that cannot be encoded. */
	"movl (%eax,%esp), %ebx", "movl (%eax,%ebx,3), %ecx", "movl (%ax), %eax", "movl (%rax), %eax", "movl (%eax,%bx), %ecx",
	"movl (%eax", "movl (%eax,", "movl (%eax,%ebx,2", "movl (%xmm0), %eax", "movl (%al), %eax",
	"movl 0x100000000(%eax), %ebx", "movl -0x80000001(%eax), %ebx", "movl 0x100000000, %eax", "movl (%eax,%ebx,0), %ecx",
	"movl (,%esp,1), %eax", "movl %gs:%eax, %ebx",

	/* An immediate outside the range of the operand. */
	"addb $256, %al", "addb $-129, %al", "movl $0x100000000, %eax", "movw $65536, %ax", "shll $256, %eax", "int $256",
	"addw $-32769, %ax", "imull $0x100000000, %eax, %ebx", "movb $foo, %al", "addb $foo, %al",
	"shll $foo, %eax", "ret $65536", "pushl $0x100000000", "movl $-0x80000001, %eax",

	/* A call or jump written with or without the star the wrong way. */
	"jmp %eax", "call %eax", "call *$5", "movl *%eax, %ebx", "jmp *foo, %eax", "call 8(%eax)", "jne *%eax", "call *foo@PLT",

	/* LOCK on an instruction that cannot be locked, or without a memory destination. */
	"lock cmpl %eax, (%ebx)", "lock movl %eax, (%ebx)", "lock addl %eax, %ebx", "lock addl (%eax), %ebx",
	"lock nop", "lock testl %eax, (%ebx)", "lock lock addl $1, (%eax)", "lock xaddl %eax, %ebx", "lock bswapl %eax",
	"lock cmpxchg8b %eax", "lock incl %eax", "lock leal (%eax), %ebx", "lock popcntl (%eax), %ecx",

	/* A lock prefix that is not the last word of a statement of prefixes, or that goes with a repeat, and a repeat written twice. */
	"lock data16", "lock rep", "rep lock", "lock lock", "rep repne",

	/* A repeat prefix on an instruction that does not take one. */
	"rep addl %eax, %ecx", "rep movl %eax, %ecx", "repne incl (%eax)", "rep call foo", "rep jmp foo", "rep pause", "rep lret", "repz lret",
	"rep iret", "rep xchgl %eax, %ecx", "rep popcntl %eax, %ecx", "rep cli",

	/* A count of bits with a byte, a store or an immediate, and in or out with the accumulator alone or a port that is none. */
	"popcntb %al, %cl", "popcntl %eax, (%ecx)", "popcntw %eax, %cx", "popcntl $1, %ecx", "tzcntl %ecx", "lzcntl %cx, %ecx",
	"inb %al", "outb %al", "inb $256", "inb foo", "inb %cx", "outl %edx", "inb",

	/* An x87 form the encoder does not take. */
	"fadd %st(1)", "fadd %st(1), %st(2)", "faddp %st(1)", "fadd (%eax)", "fld %st(8)", "fld %st(-1)", "fchs %st(1)",
	"fld %st(", "fld %st(1", "fucomip %st, %st(1)", "fcomip %st, %st(1)", "fstp (%eax)", "flds %st(1)", "fldz %st",
	"fnstsw (%eax), %ax", "fsubp %st(1), %st", "fld %eax", "fadds %st(1)",

	/* A relocation modifier the operand does not allow, or one that does not exist. */
	"movl foo@PLT(%ebx), %eax", "movl $foo@GOT, %eax", "movl $foo@PLT, %eax", "leal foo@bar(%ebx), %eax", "call foo@GOT",
	"call foo@GOTOFF", "jmp foo@ntpoff", "movl $foo@gotntpoff, %eax", "movl $foo@indntpoff, %eax", "jmp foo@indntpoff", "call foo@indntpoff", "movl $foo@tlsgd, %eax", "movl foo@tlsdesc(%ebx), %eax",
	"movl foo@gotpcrel(%ebx), %eax", "jne foo@dtpoff", "call foo@tlsgd",

	/* A string instruction with an address or a register it does not use, or with a destination outside %es. */
	"movsb (%edi), (%esi)", "movsb (%eax), (%edi)", "movsb 4(%esi), (%edi)", "movsb foo(%esi), (%edi)", "movsb foo, (%edi)",
	"movsb (%esi,%eax), (%edi)", "movsb (%esi), (%di)", "movsb (%esi), %ds:(%edi)", "cmpsb (%esi), (%edi)", "cmpsb %cs:(%edi), (%esi)",
	"stosb %al, (%esi)", "stosb %al, %fs:(%edi)", "stosb %ah, (%edi)", "stosb %cl, (%edi)", "stosb *%al, (%edi)", "lodsb *(%esi), %al",
	"scasb %gs:(%edi), %al", "insb %dl, (%edi)", "insb %edx, (%edi)", "insb (%edx), (%edi)", "outsb (%esi), (%cx)", "outsb (%esi), *%dx",

	/* A string instruction with a size its operands contradict or do not tell, or with too few or too many operands. */
	"stosb %ax, (%edi)", "lodsl (%esi), %al", "scasw (%edi), %eax", "movs (%esi), (%edi)", "lods (%esi)", "lods", "ins %dx, (%edi)",
	"movsb (%esi)", "insb (%edi)", "outsb (%esi)", "lodsb %al", "stosb %al, (%edi), %al", "lock stosb %al, (%edi)",
	"addr16 movsb (%esi), (%edi)", "movsb (%esi), %eax",

	/* The port in parentheses, which only a port instruction takes, and what cannot be a port. */
	"movw (%dx), %ax", "movb %al, (%dx)", "inb 8(%dx), %al", "inb %ds:(%dx), %al", "inb (%edx), %al", "inb (%cx), %al", "inb (%dx,%si), %al",
	"inb *(%dx), %al", "outb %al, *%dx",

	/* In 64-bit code, a 64-bit field that holds a symbol, and a modifier. */
	".code64\nmovabsq $foo, %rax", ".code64\ncall foo@PLT", ".code64\nmovl $foo@GOTOFF, %eax",

	/* The Intel syntax. */
	".intel_syntax", ".intel_syntax noprefix", ".att_syntax noprefix",

	/* Leftovers on the line, or a missing operand after a comma. */
	"movl %eax, ", "movl %eax,, %ebx", "ret %eax", "nop 1", "int", "movl $, %eax", "movl %, %eax", "movl %eax, %",
	"leave $1", "cltd %eax"
};

/*
 * The mnemonics of the encoder that take no size letter, and the stems that take b, w or l.
 */
static const char *const plain_mnemonics[] = {
	"call", "jmp", "ret", "leave", "cltd", "nop", "ud2", "hlt", "sahf", "int", "bswapl", "cmpxchg8b",
	"leal", "pushl", "popl", "imulw", "imull", "shldl", "shrdl",
	"movzbl", "movzwl", "movsbl", "movswl", "movzbw", "movsbw",
	"flds", "fldl", "fld", "fsts", "fstl", "fst", "fstps", "fstpl", "fstp", "filds", "fildl", "fildll",
	"fistps", "fistpl", "fistpll", "fchs", "fabs", "fxch", "fldz", "fld1", "fcom", "fcomp", "fcompp",
	"fucom", "fucomp", "fucompp", "fcomip", "fucomip", "fnstsw", "fnstcw", "fldcw",
	"fadds", "faddl", "fadd", "faddp", "fmuls", "fmull", "fmul", "fmulp", "fsubs", "fsubl", "fsub", "fsubp",
	"fsubrs", "fsubrl", "fsubr", "fsubrp", "fdivs", "fdivl", "fdiv", "fdivp", "fdivrs", "fdivrl", "fdivr", "fdivrp",
	"cmpxchgl", "cmpxchgb", "cmpxchgw", "xaddl", "xaddb", "xaddw", "xchgl", "xchgb", "xchgw"
};
static const char *const sized_stems[] = {
	"mov", "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp", "test", "inc", "dec", "neg", "not", "shl", "shr", "sar"
};
static const char *const long_only_stems[] = {
	"mul", "imul", "div", "idiv"
};

static void open_diagnostic_stream(void);
static void make_test_ops(void);
static int assemble_text(const char *text, struct zc_obj *obj, struct zc_diag *diag);
static size_t parse_hex(const char *hex, unsigned char *out, size_t capacity);
static const struct zc_obj_section *text_section(const struct zc_obj *obj);
static void format_bytes(const unsigned char *bytes, size_t length, char *out, size_t capacity);
static void check_bytes(const char *text, const unsigned char *actual, size_t actual_length, const unsigned char *expected, size_t expected_length);
static void check_relocations(const char *text, const struct zc_obj *obj, unsigned expected_count, const struct i386_expected_reloc *expected);
static void check_expected_text(const char *text, const unsigned char *expected, size_t expected_length);
static void check_vector(const struct i386_vector *vector);
static void check_reloc_vector(const struct i386_reloc_vector *vector);
static void check_rejected(const char *text);
static void run_vectors(const struct i386_vector *vectors, unsigned count);
static void run_reloc_vectors(const struct i386_reloc_vector *vectors, unsigned count);
static unsigned build_memory_bytes(unsigned char *out, int base, int index, unsigned scale, long displacement, int written);
static void check_memory_operand(int base, int index, unsigned scale, long displacement, int written);
static int name_is_first_word(const char *text, const char *name);
static int name_has_vector(const char *name);
static void check_mnemonic_has_vector(const char *name);
static struct i386_asm_operand op_none(void);
static struct i386_asm_operand op_reg(cg_reg reg, unsigned size);
static struct i386_asm_operand op_high(cg_reg reg);
static struct i386_asm_operand op_st(unsigned index);
static struct i386_asm_operand op_imm(int64_t value);
static struct i386_asm_operand op_mem(cg_reg base, cg_reg index, unsigned scale, int64_t displacement);
static struct i386_asm_operand op_target(int64_t value);
static void check_format(const char *mnemonic, int lock, unsigned count, struct i386_asm_operand first, struct i386_asm_operand second, struct i386_asm_operand third, const char *expected, int reassemble);
static void check_error(const struct i386_asm_inst *inst, const char *expected_message);

/*
 * Opens the scratch file the assembler's messages are written to, once.
 */
static void
open_diagnostic_stream(void)
{
	/* The file is made on first use and kept for every later assembly. */
	if (diagnostic_stream == NULL)
		diagnostic_stream = tmpfile();

	/* The tests cannot run without somewhere to put the messages. */
	if (diagnostic_stream == NULL)
		zc_internal_error(__FILE__, __LINE__, "cannot open a scratch file");
}

/*
 * Fills the test target and the operation table the assembler core is given.
 */
static void
make_test_ops(void)
{
	const struct as_target_ops *ops;

	/* The table is the one the assembler core picks for the i386 CPU, which is the encoder's own. */
	ops = as_target_ops_for(ZC_ARCH_I386);
	CHECK(ops == &i386_as_target_ops);

	/* The tests call the hooks through a copy. */
	test_ops = *ops;
	test_target = test_ops.target;
	CHECK(test_target == &zc_target_i386);
}

/*
 * Assembles a text with the i386 operation table: 0, or -1 when the assembler reported an error.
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
	zc_diag_init(diag, "test_i386_enc", diagnostic_stream);
	zc_obj_init(obj, test_target);

	/* Assembles the text. */
	status = as_assemble_ops("test.s", text, strlen(text), test_target, &test_ops, obj, diag);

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
	const struct i386_expected_reloc *expected)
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
	const struct i386_vector *vector)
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
	const struct i386_reloc_vector *vector)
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
	const struct i386_vector *vectors,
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
	const struct i386_reloc_vector *vectors,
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
 * Builds the bytes of "movl <memory>, %ecx" from the rules of the manual: the memory operand has a base
 * register or not (-1), an index register or not (-1), a scale, and a displacement that is written or not.
 *
 * Values referenced: [SDM2] Vol.2 2.1.5, Table 2-2 and Table 2-3: with no base and no index mod 00 rm 101 is
 * a bare disp32; with a base, mod 00 has no displacement (and rm 101 is not available, so ebp takes mod 01),
 * mod 01 an 8-bit one and mod 10 a 32-bit one; rm 100 announces a SIB byte, which is needed for an index and
 * for a base of esp; a SIB base of 101 with mod 00 is no base and a disp32; a SIB index of 100 is no index.
 */
static unsigned
build_memory_bytes(
	unsigned char *out,
	int base,
	int index,
	unsigned scale,
	long displacement,
	int written)
{
	unsigned length;
	unsigned scale_bits;
	unsigned mod;
	unsigned rm;
	unsigned sib;
	unsigned disp_size;
	int needs_sib;

	/* The opcode of MOV r32,r/m32, and the reg field of ecx. */
	out[0] = 0x8B;
	length = 1;
	scale_bits = 0;
	if (scale == 2)
		scale_bits = 1;
	else if (scale == 4)
		scale_bits = 2;
	else if (scale == 8)
		scale_bits = 3;

	/* No base and no index: mod 00 rm 101 and a disp32. */
	if (base < 0 && index < 0) {
		out[length] = (unsigned char)((1 << 3) | 5);
		length++;
		disp_size = 4;
	} else if (base < 0) {
		/* No base: mod 00 rm 100, a SIB with base 101, and a disp32. */
		out[length] = (unsigned char)((1 << 3) | 4);
		length++;
		out[length] = (unsigned char)((scale_bits << 6) | ((unsigned)index << 3) | 5);
		length++;
		disp_size = 4;
	} else {
		/* A base: the mod follows the displacement, and ebp has no mod 00. */
		mod = 2;
		disp_size = 4;
		if (displacement == 0 && base != 5) {
			mod = 0;
			disp_size = 0;
		} else if (displacement >= -128 && displacement <= 127) {
			mod = 1;
			disp_size = 1;
		}
		needs_sib = (index >= 0 || base == 4);
		rm = (unsigned)base;
		if (needs_sib)
			rm = 4;
		out[length] = (unsigned char)((mod << 6) | (1 << 3) | rm);
		length++;
		if (needs_sib) {
			sib = (scale_bits << 6) | (4 << 3) | (unsigned)base;
			if (index >= 0)
				sib = (scale_bits << 6) | ((unsigned)index << 3) | (unsigned)base;
			out[length] = (unsigned char)sib;
			length++;
		}
	}

	/* The displacement, least significant byte first. */
	if (disp_size == 1) {
		out[length] = (unsigned char)(displacement & 0xFF);
		length++;
	} else if (disp_size == 4) {
		out[length] = (unsigned char)(displacement & 0xFF);
		out[length + 1] = (unsigned char)((displacement >> 8) & 0xFF);
		out[length + 2] = (unsigned char)((displacement >> 16) & 0xFF);
		out[length + 3] = (unsigned char)((displacement >> 24) & 0xFF);
		length += 4;
	}

	/* Whether the displacement was written changes the text only, not the bytes. */
	ZC_UNUSED_PARAMETER(written);

	/* Reports how many bytes were built. */
	return length;
}

/*
 * Checks the assembly of one memory operand against the bytes the manual's rules give.
 */
static void
check_memory_operand(
	int base,
	int index,
	unsigned scale,
	long displacement,
	int written)
{
	unsigned char expected[16];
	char text[TEXT_SIZE];
	char memory[64];
	unsigned length;

	/* Writes the operand in AT&T syntax: the displacement when written, then the registers in parentheses. */
	memory[0] = '\0';
	if (written)
		sprintf(memory, "%ld", displacement);
	if (base >= 0 || index >= 0) {
		strcat(memory, "(");
		if (base >= 0) {
			strcat(memory, "%");
			strcat(memory, names32[base]);
		}
		if (index >= 0) {
			strcat(memory, ",%");
			strcat(memory, names32[index]);
			sprintf(memory + strlen(memory), ",%u", scale);
		}
		strcat(memory, ")");
	}
	sprintf(text, "movl %s, %%ecx", memory);

	/* Builds the expected bytes and compares. */
	length = build_memory_bytes(expected, base, index, scale, displacement, written);
	check_expected_text(text, expected, length);
}

/*
 * Tells whether a text begins with a name followed by a space or the end of the text.
 */
static int
name_is_first_word(
	const char *text,
	const char *name)
{
	size_t length;
	int different;

	/* The text must begin with the name. */
	length = strlen(name);
	different = strncmp(text, name, length);
	if (different != 0)
		return 0;

	/* And the name must end there. */
	if (text[length] == ' ' || text[length] == '\0')
		return 1;

	/* A longer word that begins with the name is another word. */
	return 0;
}

/*
 * Tells whether any worked vector has this mnemonic as the first word (after "lock ").
 */
static int
name_has_vector(
	const char *name)
{
	static const struct i386_vector *const tables[] = {
		crt_vectors, mov_vectors, alu_vectors, unary_vectors, shift_vectors, imm_vectors, misc_vectors,
		condition_vectors, atomic_vectors, gs_vectors, x87_vectors, modrm_vectors
	};
	static const unsigned counts[] = {
		ZC_COUNTOF(crt_vectors), ZC_COUNTOF(mov_vectors), ZC_COUNTOF(alu_vectors), ZC_COUNTOF(unary_vectors),
		ZC_COUNTOF(shift_vectors), ZC_COUNTOF(imm_vectors), ZC_COUNTOF(misc_vectors), ZC_COUNTOF(condition_vectors),
		ZC_COUNTOF(atomic_vectors), ZC_COUNTOF(gs_vectors), ZC_COUNTOF(x87_vectors), ZC_COUNTOF(modrm_vectors)
	};
	const char *text;
	unsigned table;
	unsigned row;
	int different;
	int found;

	/* Looks through every table of vectors. */
	for (table = 0;
	     table < ZC_COUNTOF(tables);
	     table++) {
		for (row = 0;
		     row < counts[table];
		     row++) {
			text = tables[table][row].text;
			different = strncmp(text, "lock ", 5);
			if (different == 0)
				text += 5;
			found = name_is_first_word(text, name);
			if (found)
				return 1;
		}
	}

	/* The mnemonic is in no vector. */
	return 0;
}

/*
 * Checks that a mnemonic of the encoder has a worked vector.
 */
static void
check_mnemonic_has_vector(
	const char *name)
{
	int found;

	/* Looks for the mnemonic in the tables. */
	found = name_has_vector(name);
	check_count++;
	if (!found) {
		sprintf(check_message, "mnemonic %s has no worked vector", name);
		check_fail(__FILE__, __LINE__, check_message);
	}
}

/*
 * Returns an operand that is nothing: the unused operands of an instruction.
 */
static struct i386_asm_operand
op_none(void)
{
	struct i386_asm_operand operand;

	/* All fields zero. */
	memset(&operand, 0, sizeof(operand));

	/* The empty operand. */
	return operand;
}

/*
 * Returns a general register operand of size 1, 2 or 4 bytes.
 */
static struct i386_asm_operand
op_reg(
	cg_reg reg,
	unsigned size)
{
	struct i386_asm_operand operand;

	/* A register of the size. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = I386_OPD_REG;
	operand.reg = reg;
	operand.size = size;

	/* The register operand. */
	return operand;
}

/*
 * Returns a high byte register operand (ah, ch, dh, bh) of the register named by the low register.
 */
static struct i386_asm_operand
op_high(
	cg_reg reg)
{
	struct i386_asm_operand operand;

	/* A one-byte register that is the high half of a 16-bit one. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = I386_OPD_REG;
	operand.reg = reg;
	operand.size = 1;
	operand.high_byte = 1;

	/* The register operand. */
	return operand;
}

/*
 * Returns an x87 register operand st(index).
 */
static struct i386_asm_operand
op_st(
	unsigned index)
{
	struct i386_asm_operand operand;

	/* An x87 stack register. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = I386_OPD_ST;
	operand.st_index = index;

	/* The register operand. */
	return operand;
}

/*
 * Returns an immediate operand with a constant value.
 */
static struct i386_asm_operand
op_imm(
	int64_t value)
{
	struct i386_asm_operand operand;

	/* A constant expression. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = I386_OPD_IMM;
	operand.expr.is_constant = 1;
	operand.expr.value = value;

	/* The immediate operand. */
	return operand;
}

/*
 * Returns a memory operand with a constant displacement; a base or an index of CG_REG_NONE is absent.
 */
static struct i386_asm_operand
op_mem(
	cg_reg base,
	cg_reg index,
	unsigned scale,
	int64_t displacement)
{
	struct i386_asm_operand operand;

	/* A memory operand with its registers and constant displacement. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = I386_OPD_MEM;
	operand.base = base;
	operand.index = index;
	operand.scale = scale;
	operand.expr.is_constant = 1;
	operand.expr.value = displacement;

	/* The memory operand. */
	return operand;
}

/*
 * Returns a bare address or branch target operand with a constant value.
 */
static struct i386_asm_operand
op_target(
	int64_t value)
{
	struct i386_asm_operand operand;

	/* A constant expression that stands alone. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = I386_OPD_TARGET;
	operand.expr.is_constant = 1;
	operand.expr.value = value;
	operand.scale = 1;

	/* The target operand. */
	return operand;
}

/*
 * Checks the canonical text of one instruction, and (when asked) that the text assembles to the bytes the
 * encoder gives the instruction itself.
 */
static void
check_format(
	const char *mnemonic,
	int lock,
	unsigned count,
	struct i386_asm_operand first,
	struct i386_asm_operand second,
	struct i386_asm_operand third,
	const char *expected,
	int reassemble)
{
	struct i386_asm_inst inst;
	struct i386_encoded encoded;
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	const char *message;
	char text[TEXT_SIZE];
	int status;

	/* Builds the instruction from its parts. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = mnemonic;
	inst.lock = lock;
	inst.operand_count = count;
	inst.op[0] = first;
	inst.op[1] = second;
	inst.op[2] = third;

	/* Writes the text and compares it with the text the rules give. */
	status = i386_format_inst(&inst, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, expected);
	if (!reassemble)
		return;

	/* The text must assemble to the bytes of the instruction. */
	status = i386_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	status = assemble_text(text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		sprintf(check_message, "[%.200s] the canonical text did not assemble", text);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}
	section = text_section(&obj);
	check_bytes(text, section->data.data, section->data.length, encoded.bytes, encoded.length);
	zc_obj_free(&obj);
}

/*
 * Checks that the encoder alone refuses an instruction with the message.
 */
static void
check_error(
	const struct i386_asm_inst *inst,
	const char *expected_message)
{
	struct i386_encoded encoded;
	const char *message;
	int status;

	/* The refusal and its reason. */
	status = i386_encode(inst, &encoded, &message);
	CHECK_I64(status, -1);
	CHECK_STR(message, expected_message);
}

/* Checks the worked vectors of every instruction group. */
static void
test_enc_vectors(void)
{
	unsigned char expected[16];
	char text[TEXT_SIZE];
	unsigned alu_index;
	unsigned form_index;
	unsigned stem;
	unsigned number;
	unsigned length;
	unsigned digit;
	static const char *const shift_names[3] = { "shl", "shr", "sar" };
	static const unsigned shift_digits[3] = { 4, 5, 7 };

	/* The worked vectors, group by group. */
	run_vectors(crt_vectors, ZC_COUNTOF(crt_vectors));
	run_vectors(mov_vectors, ZC_COUNTOF(mov_vectors));
	run_vectors(alu_vectors, ZC_COUNTOF(alu_vectors));
	run_vectors(unary_vectors, ZC_COUNTOF(unary_vectors));
	run_vectors(shift_vectors, ZC_COUNTOF(shift_vectors));
	run_vectors(imm_vectors, ZC_COUNTOF(imm_vectors));
	run_vectors(misc_vectors, ZC_COUNTOF(misc_vectors));
	run_vectors(string_vectors, ZC_COUNTOF(string_vectors));
	run_vectors(condition_vectors, ZC_COUNTOF(condition_vectors));
	run_vectors(atomic_vectors, ZC_COUNTOF(atomic_vectors));
	run_vectors(gs_vectors, ZC_COUNTOF(gs_vectors));
	run_vectors(x87_vectors, ZC_COUNTOF(x87_vectors));

	/* Every register pair of the arithmetic and move instructions: ModRM 11 reg rm with reg the source. */
	for (alu_index = 0;
	     alu_index < ZC_COUNTOF(alu_instructions);
	     alu_index++) {
		for (number = 0;
		     number < 64;
		     number++) {
			/* The 32-bit form: opcode+1 /r. */
			sprintf(text, "%sl %%%s, %%%s", alu_instructions[alu_index].name, names32[number >> 3], names32[number & 7]);
			expected[0] = (unsigned char)(alu_instructions[alu_index].opcode + 1);
			expected[1] = (unsigned char)(0xC0 | number);
			check_expected_text(text, expected, 2);

			/* The 16-bit form carries the operand-size prefix. */
			sprintf(text, "%sw %%%s, %%%s", alu_instructions[alu_index].name, names16[number >> 3], names16[number & 7]);
			expected[0] = 0x66;
			expected[1] = (unsigned char)(alu_instructions[alu_index].opcode + 1);
			expected[2] = (unsigned char)(0xC0 | number);
			check_expected_text(text, expected, 3);

			/* The 8-bit form: opcode /r, with ah to bh as the numbers 4 to 7. */
			sprintf(text, "%sb %%%s, %%%s", alu_instructions[alu_index].name, names8[number >> 3], names8[number & 7]);
			expected[0] = (unsigned char)alu_instructions[alu_index].opcode;
			expected[1] = (unsigned char)(0xC0 | number);
			check_expected_text(text, expected, 2);
		}
	}

	/* The immediate forms of every arithmetic instruction with every register: 83 /digit ib, and 81 /digit id. */
	for (alu_index = 0;
	     alu_index < ZC_COUNTOF(alu_instructions);
	     alu_index++) {
		digit = alu_instructions[alu_index].digit;
		for (number = 0;
		     number < 8;
		     number++) {
			sprintf(text, "%sl $-3, %%%s", alu_instructions[alu_index].name, names32[number]);
			expected[0] = 0x83;
			expected[1] = (unsigned char)(0xC0 | (digit << 3) | number);
			expected[2] = 0xFD;
			check_expected_text(text, expected, 3);
			sprintf(text, "%sl $300, %%%s", alu_instructions[alu_index].name, names32[number]);
			if (number == 0) {
				/* The accumulator has its own opcode, 05 + 8 * digit. */
				expected[0] = (unsigned char)(0x05 | (digit << 3));
				expected[1] = 0x2C;
				expected[2] = 0x01;
				expected[3] = 0x00;
				expected[4] = 0x00;
				check_expected_text(text, expected, 5);
				continue;
			}
			expected[0] = 0x81;
			expected[2] = 0x2C;
			expected[3] = 0x01;
			expected[4] = 0x00;
			expected[5] = 0x00;
			check_expected_text(text, expected, 6);
		}
	}

	/* The move instructions with every register pair. */
	for (number = 0;
	     number < 64;
	     number++) {
		sprintf(text, "movl %%%s, %%%s", names32[number >> 3], names32[number & 7]);
		expected[0] = 0x89;
		expected[1] = (unsigned char)(0xC0 | number);
		check_expected_text(text, expected, 2);
		sprintf(text, "movw %%%s, %%%s", names16[number >> 3], names16[number & 7]);
		expected[0] = 0x66;
		expected[1] = 0x89;
		expected[2] = (unsigned char)(0xC0 | number);
		check_expected_text(text, expected, 3);
		sprintf(text, "movb %%%s, %%%s", names8[number >> 3], names8[number & 7]);
		expected[0] = 0x88;
		expected[1] = (unsigned char)(0xC0 | number);
		check_expected_text(text, expected, 2);
		sprintf(text, "movzbl %%%s, %%%s", names8[number & 7], names32[number >> 3]);
		expected[0] = 0x0F;
		expected[1] = 0xB6;
		expected[2] = (unsigned char)(0xC0 | ((number >> 3) << 3) | (number & 7));
		check_expected_text(text, expected, 3);
		sprintf(text, "xchgl %%%s, %%%s", names32[number >> 3], names32[number & 7]);
		if ((number >> 3) == 0 || (number & 7) == 0) {
			/* The accumulator with a register is 90 + the register's number (the other register of the pair). */
			expected[0] = (unsigned char)(0x90 + ((number >> 3) | (number & 7)));
			check_expected_text(text, expected, 1);
		} else {
			/* The second operand is the register field and the first is r/m. */
			expected[0] = 0x87;
			expected[1] = (unsigned char)(0xC0 | ((number & 7) << 3) | (number >> 3));
			check_expected_text(text, expected, 2);
		}
		sprintf(text, "testl %%%s, %%%s", names32[number >> 3], names32[number & 7]);
		expected[0] = 0x85;
		expected[1] = (unsigned char)(0xC0 | number);
		check_expected_text(text, expected, 2);
		sprintf(text, "imull %%%s, %%%s", names32[number & 7], names32[number >> 3]);
		expected[0] = 0x0F;
		expected[1] = 0xAF;
		expected[2] = (unsigned char)(0xC0 | number);
		check_expected_text(text, expected, 3);
	}

	/* The +r forms take the register number into the last opcode byte: push, pop, mov immediate, bswap. */
	for (number = 0;
	     number < 8;
	     number++) {
		sprintf(text, "pushl %%%s", names32[number]);
		expected[0] = (unsigned char)(0x50 + number);
		check_expected_text(text, expected, 1);
		sprintf(text, "popl %%%s", names32[number]);
		expected[0] = (unsigned char)(0x58 + number);
		check_expected_text(text, expected, 1);
		sprintf(text, "movl $258, %%%s", names32[number]);
		expected[0] = (unsigned char)(0xB8 + number);
		expected[1] = 0x02;
		expected[2] = 0x01;
		expected[3] = 0x00;
		expected[4] = 0x00;
		check_expected_text(text, expected, 5);
		sprintf(text, "movb $9, %%%s", names8[number]);
		expected[0] = (unsigned char)(0xB0 + number);
		expected[1] = 0x09;
		check_expected_text(text, expected, 2);
		sprintf(text, "movw $9, %%%s", names16[number]);
		expected[0] = 0x66;
		expected[1] = (unsigned char)(0xB8 + number);
		expected[2] = 0x09;
		expected[3] = 0x00;
		check_expected_text(text, expected, 4);
		sprintf(text, "bswapl %%%s", names32[number]);
		expected[0] = 0x0F;
		expected[1] = (unsigned char)(0xC8 + number);
		check_expected_text(text, expected, 2);
		sprintf(text, "incl %%%s", names32[number]);
		expected[0] = (unsigned char)(0x40 + number);
		check_expected_text(text, expected, 1);
		sprintf(text, "decl %%%s", names32[number]);
		expected[0] = (unsigned char)(0x48 + number);
		check_expected_text(text, expected, 1);
		sprintf(text, "call *%%%s", names32[number]);
		expected[0] = 0xFF;
		expected[1] = (unsigned char)(0xD0 | number);
		check_expected_text(text, expected, 2);
		sprintf(text, "jmp *%%%s", names32[number]);
		expected[0] = 0xFF;
		expected[1] = (unsigned char)(0xE0 | number);
		check_expected_text(text, expected, 2);
	}

	/* The shifts with every register and the three shifts of each width. */
	for (stem = 0;
	     stem < 3;
	     stem++) {
		for (number = 0;
		     number < 8;
		     number++) {
			sprintf(text, "%sl $5, %%%s", shift_names[stem], names32[number]);
			expected[0] = 0xC1;
			expected[1] = (unsigned char)(0xC0 | (shift_digits[stem] << 3) | number);
			expected[2] = 0x05;
			check_expected_text(text, expected, 3);
			sprintf(text, "%sl %%cl, %%%s", shift_names[stem], names32[number]);
			expected[0] = 0xD3;
			check_expected_text(text, expected, 2);
		}
	}

	/* The x87 arithmetic instructions: the memory forms, and each register number of the register forms. */
	for (form_index = 0;
	     form_index < ZC_COUNTOF(x87_arithmetics);
	     form_index++) {
		sprintf(text, "%ss (%%eax)", x87_arithmetics[form_index].name);
		expected[0] = 0xD8;
		expected[1] = (unsigned char)(x87_arithmetics[form_index].digit << 3);
		check_expected_text(text, expected, 2);
		sprintf(text, "%sl 8(%%esp)", x87_arithmetics[form_index].name);
		expected[0] = 0xDC;
		expected[1] = (unsigned char)(0x44 | (x87_arithmetics[form_index].digit << 3));
		expected[2] = 0x24;
		expected[3] = 0x08;
		check_expected_text(text, expected, 4);
		for (number = 0;
		     number < 8;
		     number++) {
			sprintf(text, "%s %%st(%u), %%st", x87_arithmetics[form_index].name, number);
			expected[0] = 0xD8;
			expected[1] = (unsigned char)(x87_arithmetics[form_index].st_destination + number);
			check_expected_text(text, expected, 2);
			sprintf(text, "%s %%st, %%st(%u)", x87_arithmetics[form_index].name, number);
			expected[0] = 0xDC;
			expected[1] = (unsigned char)(x87_arithmetics[form_index].sti_destination + number);
			if (number == 0) {
				/* With st(0) on both sides the two forms mean the same: the encoder writes the first one, D8. */
				expected[0] = 0xD8;
				expected[1] = (unsigned char)x87_arithmetics[form_index].st_destination;
			}
			check_expected_text(text, expected, 2);
			sprintf(text, "%sp %%st, %%st(%u)", x87_arithmetics[form_index].name, number);
			expected[0] = 0xDE;
			expected[1] = (unsigned char)(x87_arithmetics[form_index].pop + number);
			check_expected_text(text, expected, 2);
		}
	}

	/* The one-operand x87 forms with each register number: the number is added to the second opcode byte. */
	for (form_index = 0;
	     form_index < ZC_COUNTOF(x87_register_cases);
	     form_index++) {
		for (number = 0;
		     number < 8;
		     number++) {
			sprintf(text, x87_register_cases[form_index].text, number);
			expected[0] = (unsigned char)x87_register_cases[form_index].first;
			expected[1] = (unsigned char)(x87_register_cases[form_index].second + number);
			check_expected_text(text, expected, 2);
		}
	}

	/* Every register of the byte, word and long forms of the one-operand arithmetic instructions: F6/F7 and FE/FF with /digit. */
	for (number = 0;
	     number < 8;
	     number++) {
		sprintf(text, "negb %%%s", names8[number]);
		expected[0] = 0xF6;
		expected[1] = (unsigned char)(0xD8 | number);
		check_expected_text(text, expected, 2);
		sprintf(text, "notw %%%s", names16[number]);
		expected[0] = 0x66;
		expected[1] = 0xF7;
		expected[2] = (unsigned char)(0xD0 | number);
		check_expected_text(text, expected, 3);
		sprintf(text, "incb %%%s", names8[number]);
		expected[0] = 0xFE;
		expected[1] = (unsigned char)(0xC0 | number);
		check_expected_text(text, expected, 2);
		sprintf(text, "decw %%%s", names16[number]);
		expected[0] = 0x66;
		expected[1] = (unsigned char)(0x48 + number);
		check_expected_text(text, expected, 2);
	}

	/* The conditions with the sixteen codes and their aliases were worked in the vectors; every name is also an alias-consistent pair. */
	length = 0;
	for (form_index = 0;
	     form_index < ZC_COUNTOF(condition_cases);
	     form_index++) {
		if (condition_cases[form_index].code < 16)
			length++;
	}
	CHECK_U64(length, ZC_COUNTOF(condition_cases));
}

/* Checks every ModRM and SIB form of a memory operand: base, index, scale and displacement. */
static void
test_enc_modrm_sib(void)
{
	static const long displacements[] = {
		0, 1, -1, 5, -5, 127, -128, 128, -129, 255, 256, 0x12345678L, -0x12345678L, 2147483647L, -2147483647L - 1
	};
	static const unsigned scales[] = { 1, 2, 4, 8 };
	unsigned base_index;
	unsigned index_index;
	unsigned scale_index;
	unsigned disp_index;
	int base;
	int index;

	/* The worked vectors: the special bases, the edges of the displacement sizes, the index forms. */
	run_vectors(modrm_vectors, ZC_COUNTOF(modrm_vectors));

	/* Every combination of base (none or one of 8), index (none or one of 8 less esp), scale and displacement. */
	for (base_index = 0;
	     base_index < 9;
	     base_index++) {
		for (index_index = 0;
		     index_index < 9;
		     index_index++) {
			base = (int)base_index - 1;
			index = (int)index_index - 1;
			if (index == 4)
				continue;
			for (scale_index = 0;
			     scale_index < ZC_COUNTOF(scales);
			     scale_index++) {
				if (index < 0 && scale_index != 0)
					continue;
				for (disp_index = 0;
				     disp_index < ZC_COUNTOF(displacements);
				     disp_index++) {
					check_memory_operand(base, index, scales[scale_index], displacements[disp_index], 1);
				}
			}

			/* The displacement left out is 0 when there are registers. */
			if (base >= 0 || index >= 0)
				check_memory_operand(base, index, 1, 0, 0);
		}
	}
}

/* Checks the relocation each operand with a symbol leaves, and the distance to the end of the instruction. */
static void
test_enc_relocs(void)
{
	struct i386_asm_inst inst;
	struct i386_encoded encoded;
	const char *message;
	int status;

	/* The worked vectors give the bytes, relocation types, offsets and addends of every row of the relocation table. */
	run_reloc_vectors(reloc_vectors, ZC_COUNTOF(reloc_vectors));
	run_reloc_vectors(jcc_reloc_vectors, ZC_COUNTOF(jcc_reloc_vectors));

	/* The encoder alone: a call target leaves one PC-relative fixup whose bias is -4 (the field is the last 4 bytes). */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "call";
	inst.operand_count = 1;
	inst.op[0].kind = I386_OPD_TARGET;
	inst.op[0].expr.symbol = 1;
	status = i386_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.length, 5);
	CHECK_U64(encoded.fixup_count, 1);
	CHECK_U64(encoded.fixups[0].offset, 1);
	CHECK_U64(encoded.fixups[0].size, 4);
	CHECK(encoded.fixups[0].pc_relative);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_386_PC32);
	CHECK_I64(encoded.fixups[0].pc_bias, -4);
	CHECK_U64(encoded.fixups[0].expr.symbol, 1);

	/* The same with @PLT: the type changes, nothing else. */
	inst.op[0].expr.modifier = I386_MOD_PLT;
	status = i386_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_386_PLT32);
	CHECK_I64(encoded.fixups[0].pc_bias, -4);

	/* A conditional jump: the field is after two opcode bytes. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "jne";
	inst.operand_count = 1;
	inst.op[0].kind = I386_OPD_TARGET;
	inst.op[0].expr.symbol = 1;
	status = i386_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.length, 6);
	CHECK_U64(encoded.fixups[0].offset, 2);
	CHECK_I64(encoded.fixups[0].pc_bias, -4);

	/* An absolute address is not PC-relative: no bias and the 32 type. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movl";
	inst.operand_count = 2;
	inst.op[0].kind = I386_OPD_MEM;
	inst.op[0].scale = 1;
	inst.op[0].expr.symbol = 1;
	inst.op[1].kind = I386_OPD_REG;
	inst.op[1].reg = I386_EAX;
	inst.op[1].size = 4;
	status = i386_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.length, 5);
	CHECK_U64(encoded.bytes[0], 0xA1);
	CHECK_U64(encoded.fixup_count, 1);
	CHECK_U64(encoded.fixups[0].offset, 1);
	CHECK(!encoded.fixups[0].pc_relative);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_386_32);
	CHECK_I64(encoded.fixups[0].pc_bias, 0);

	/* Two symbols in one instruction: the displacement field comes first, then the immediate. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movl";
	inst.operand_count = 2;
	inst.op[0].kind = I386_OPD_IMM;
	inst.op[0].expr.symbol = 2;
	inst.op[1].kind = I386_OPD_MEM;
	inst.op[1].base = I386_EBX;
	inst.op[1].scale = 1;
	inst.op[1].expr.symbol = 1;
	inst.op[1].expr.modifier = I386_MOD_GOTOFF;
	status = i386_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.length, 10);
	CHECK_U64(encoded.fixup_count, 2);
	CHECK_U64(encoded.fixups[0].offset, 2);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_386_GOTOFF);
	CHECK_U64(encoded.fixups[1].offset, 6);
	CHECK_U64(encoded.fixups[1].reloc_type, ZC_R_386_32);
	CHECK_I64(encoded.fixups[1].pc_bias, 0);

	/* A bare address built by hand with registers set: the registers are ignored, the operand is an absolute address. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movl";
	inst.operand_count = 2;
	inst.op[0] = op_target(0x1000);
	inst.op[0].base = I386_EAX;
	inst.op[0].index = I386_ECX;
	inst.op[1] = op_reg(I386_EAX, 4);
	status = i386_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.length, 5);
	CHECK_U64(encoded.bytes[0], 0xA1);
	CHECK_U64(encoded.bytes[2], 0x10);

	/* The encoder alone leaves a reference to the global offset table as R_386_32: the assembler hook, which knows names, converts it. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "addl";
	inst.operand_count = 2;
	inst.op[0].kind = I386_OPD_IMM;
	inst.op[0].expr.symbol = 3;
	inst.op[1].kind = I386_OPD_REG;
	inst.op[1].reg = I386_EBX;
	inst.op[1].size = 4;
	status = i386_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_386_32);
	CHECK_U64(encoded.fixups[0].offset, 2);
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
	zc_diag_init(&diag, "test_i386_enc", diagnostic_stream);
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
		status = test_ops.apply_fixup(&ctx, &fixup, place, fixup_cases[index].value);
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

	/* A refused fixup reported an error each time: counted from the cases. */
	count = 0;
	for (index = 0;
	     index < ZC_COUNTOF(fixup_cases);
	     index++) {
		if (fixup_cases[index].status == -1)
			count++;
	}
	CHECK_U64(diag.error_count, count);

	/* A local label in the same section is resolved by the assembler through the writer: calls and jumps, forward and backward. */
	check_expected_text("call 1f\nnop\n1: nop", (const unsigned char *)"\xE8\x01\x00\x00\x00\x90\x90", 7);
	check_expected_text("1: nop\ncall 1b", (const unsigned char *)"\x90\xE8\xFA\xFF\xFF\xFF", 6);
	check_expected_text("jne 1f\nnop\n1: nop", (const unsigned char *)"\x75\x01\x90\x90", 4);
	check_expected_text("1: jmp 1b", (const unsigned char *)"\xEB\xFE", 2);
	check_expected_text("foo: call foo@PLT", (const unsigned char *)"\xE8\xFB\xFF\xFF\xFF", 5);
	check_expected_text("call foo\nfoo:", (const unsigned char *)"\xE8\x00\x00\x00\x00", 5);
	check_expected_text("jmp 2f\n1: nop\n2: jmp 1b", (const unsigned char *)"\xEB\x01\x90\xEB\xFD", 5);

	/* A selector of a far pointer and an unsigned byte that are distances of labels, before or after, fold into numbers. */
	check_expected_text("a: .quad 0\nb: ljmp $(b - a), $0", (const unsigned char *)"\0\0\0\0\0\0\0\0\xEA\0\0\0\0\x08\0", 15);
	check_expected_text("ljmp $(b - a), $0\na: .quad 0\nb:", (const unsigned char *)"\xEA\0\0\0\0\x08\0\0\0\0\0\0\0\0\0", 15);
	check_expected_text("a: int $(b - a - 2)\nnop\nb:", (const unsigned char *)"\xCD\x01\x90", 3);
	check_expected_text("a: movb $(b - a), %al\nb:", (const unsigned char *)"\xB0\x02", 2);
	check_rejected("ljmp $foo, $0");
	check_rejected("int $foo");

	/* A selector is unsigned: a distance after that folds below 0, or past 65535, is refused like the same constant. */
	check_rejected("ljmp $(a - b), $0\na: .quad 0\nb:");
	check_rejected("ljmp $(b - a), $0\na: .skip 65536\nb:");

	/* A 32-bit PC-relative field wraps modulo 2^32: a distance back by 2^31 or more lands where the matching distance forward does. */
	check_expected_text("jmp .+2147483648", (const unsigned char *)"\xE9\xFB\xFF\xFF\x7F", 5);
	check_expected_text("jmp .-2147483648", (const unsigned char *)"\xE9\xFB\xFF\xFF\x7F", 5);
	check_expected_text("jmp .-2147483644", (const unsigned char *)"\xE9\xFF\xFF\xFF\x7F", 5);
	check_expected_text("jne .-2147483643", (const unsigned char *)"\x0F\x85\xFF\xFF\xFF\x7F", 6);

	/* Data fields are written through the same hook, with their ranges. */
	check_expected_text(".long 5\n.long -1\n.short 65535\n.byte 255\n.byte -128",
		(const unsigned char *)"\x05\x00\x00\x00\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x80", 12);
	check_expected_text(".long 0xffffffff\n.short -32768\n.byte 0",
		(const unsigned char *)"\xFF\xFF\xFF\xFF\x00\x80\x00", 7);
	check_rejected(".byte 256");
	check_rejected(".byte -129");
	check_rejected(".short 65536");
	check_rejected(".short -32769");
	check_rejected(".long 4294967296");
	check_rejected(".long -2147483649");
}

/* Checks that text the encoder cannot take is refused with an error, and the messages of the encoder alone. */
static void
test_enc_errors(void)
{
	struct i386_asm_inst inst;
	struct i386_encoded encoded;
	const char *message;
	unsigned index;
	int status;

	/* Every text of the list is refused and reported. */
	for (index = 0;
	     index < ZC_COUNTOF(rejected_texts);
	     index++)
		check_rejected(rejected_texts[index]);

	/* The one directive of this target that is accepted: .code32 (and an unknown directive is the core's error). */
	check_expected_text(".code32\nnop", (const unsigned char *)"\x90", 1);
	check_rejected(".code128");

	/* The encoder alone refuses more operands than any form has, and says why. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "nop";
	inst.operand_count = 4;
	check_error(&inst, "too many operands");

	/* An unknown mnemonic is told apart from operands that do not fit. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "frobnicate";
	check_error(&inst, "unknown instruction");
	inst.mnemonic = "jfoo";
	check_error(&inst, "unknown instruction");
	inst.mnemonic = "a-very-long-mnemonic-that-does-not-fit";
	check_error(&inst, "unknown instruction");
	inst.mnemonic = "ret";
	inst.operand_count = 1;
	inst.op[0] = op_reg(I386_EAX, 4);
	check_error(&inst, "operand combination not supported");

	/* A byte register that does not exist, built by hand: esi as a one-byte register. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movb";
	inst.operand_count = 2;
	inst.op[0] = op_reg(I386_ESI, 1);
	inst.op[1] = op_reg(I386_EAX, 1);
	check_error(&inst, "operand combination not supported");

	/* A memory operand built by hand that no parser would make: esp as an index, a bad base, a scale of 3. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movl";
	inst.operand_count = 2;
	inst.op[0] = op_mem(I386_EAX, I386_ESP, 1, 0);
	inst.op[1] = op_reg(I386_EBX, 4);
	check_error(&inst, "invalid memory operand");
	inst.op[0] = op_mem(I386_EAX, I386_ECX, 1, 0);
	status = i386_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	inst.op[0] = op_mem(I386_EAX, I386_ECX, 3, 0);
	check_error(&inst, "invalid memory operand");
	inst.op[0] = op_mem(I386_REG_LIMIT, CG_REG_NONE, 1, 0);
	check_error(&inst, "invalid memory operand");
	inst.op[0] = op_mem(CG_REG_NONE, I386_REG_LIMIT, 1, 0);
	check_error(&inst, "invalid memory operand");

	/* A displacement that does not fit 32 bits, by hand. */
	inst.op[0] = op_mem(I386_EAX, CG_REG_NONE, 1, (int64_t)4294967295 + 1);
	check_error(&inst, "displacement does not fit in 32 bits");
	inst.op[0] = op_mem(I386_EAX, CG_REG_NONE, 1, -(int64_t)2147483648 - 1);
	check_error(&inst, "displacement does not fit in 32 bits");

	/* A modifier on the wrong operand, by hand: @PLT on a displacement, @GOT on an immediate. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movl";
	inst.operand_count = 2;
	inst.op[0] = op_mem(I386_EBX, CG_REG_NONE, 1, 0);
	inst.op[0].expr.is_constant = 0;
	inst.op[0].expr.symbol = 1;
	inst.op[0].expr.modifier = I386_MOD_PLT;
	inst.op[1] = op_reg(I386_EAX, 4);
	check_error(&inst, "relocation modifier not allowed in this operand");
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movl";
	inst.operand_count = 2;
	inst.op[0] = op_imm(0);
	inst.op[0].expr.is_constant = 0;
	inst.op[0].expr.symbol = 1;
	inst.op[0].expr.modifier = I386_MOD_GOT;
	inst.op[1] = op_reg(I386_EAX, 4);
	check_error(&inst, "relocation modifier not allowed in this operand");

	/* A call written with a memory operand but no star is no branch target: only a bare expression is. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "call";
	inst.operand_count = 1;
	inst.op[0] = op_mem(I386_EAX, CG_REG_NONE, 1, 8);
	check_error(&inst, "operand combination not supported");

	/* An expression that is marked constant holds no symbol, and one with only a subtracted symbol holds one. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movl";
	inst.operand_count = 2;
	inst.op[0] = op_imm(7);
	inst.op[0].expr.symbol = 5;
	inst.op[1] = op_reg(I386_EAX, 4);
	status = i386_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.fixup_count, 0);
	CHECK_U64(encoded.bytes[1], 7);
	inst.op[0].expr.symbol = 0;
	inst.op[0].expr.minus_symbol = 5;
	inst.op[0].expr.is_constant = 0;
	status = i386_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.fixup_count, 1);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_386_32);

	/* A LOCK prefix on an instruction that cannot take one, by hand. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movl";
	inst.lock = 1;
	inst.operand_count = 2;
	inst.op[0] = op_reg(I386_EAX, 4);
	inst.op[1] = op_mem(I386_EBX, CG_REG_NONE, 1, 0);
	check_error(&inst, "lock prefix needs a read-modify-write instruction with a memory destination");

	/* Unsized instructions with only immediate/memory operands report an ambiguous operand size. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "shl";
	inst.operand_count = 2;
	inst.op[0] = op_imm(1);
	inst.op[1] = op_mem(I386_EAX, CG_REG_NONE, 1, 0);
	check_error(&inst, "ambiguous operand size: write 'shlb', 'shlw' or 'shll'");
	inst.op[0] = op_reg(I386_ECX, 1);
	check_error(&inst, "ambiguous operand size: write 'shlb', 'shlw' or 'shll'");

	inst.mnemonic = "rol";
	inst.op[0] = op_imm(1);
	check_error(&inst, "ambiguous operand size: write 'rolb', 'rolw' or 'roll'");

	inst.mnemonic = "add";
	check_error(&inst, "ambiguous operand size: write 'addb', 'addw' or 'addl'");

	inst.mnemonic = "test";
	check_error(&inst, "ambiguous operand size: write 'testb', 'testw' or 'testl'");

	inst.mnemonic = "inc";
	inst.operand_count = 1;
	inst.op[0] = op_mem(I386_EAX, CG_REG_NONE, 1, 0);
	check_error(&inst, "ambiguous operand size: write 'incb', 'incw' or 'incl'");

	inst.mnemonic = "dec";
	check_error(&inst, "ambiguous operand size: write 'decb', 'decw' or 'decl'");

	inst.mnemonic = "not";
	check_error(&inst, "ambiguous operand size: write 'notb', 'notw' or 'notl'");

	inst.mnemonic = "neg";
	check_error(&inst, "ambiguous operand size: write 'negb', 'negw' or 'negl'");

	/* Instructions that stand next to a refused one are still assembled: an error does not stop the rest. */
	check_rejected("movl %al, %eax\nnop");
}

/* Checks the padding, the data relocations, the modifier names and the directive hook. */
static void
test_enc_fill_and_data_reloc(void)
{
	struct as_ctx ctx;
	struct zc_diag diag;
	unsigned char place[8];
	unsigned char expected[8];
	unsigned count;
	int status;

	/* The padding of code is the one-byte no-operation, whatever the size. */
	memset(place, 0, sizeof(place));
	status = test_ops.fill_code(place, 8);
	CHECK_I64(status, 0);
	memset(expected, 0x90, sizeof(expected));
	check_bytes("fill_code 8", place, 8, expected, 8);
	memset(place, 0, sizeof(place));
	status = test_ops.fill_code(place, 3);
	CHECK_I64(status, 0);
	check_bytes("fill_code 3", place, 8, (const unsigned char *)"\x90\x90\x90\x00\x00\x00\x00\x00", 8);
	status = i386_as_fill_code(place, 0);
	CHECK_I64(status, 0);
	check_expected_text("nop\n.balign 4\nnop", (const unsigned char *)"\x90\x90\x90\x90\x90", 5);

	/* The relocation of a data directive by size, PC-relative or not, and with the one modifier a data value may carry. */
	CHECK_U64(test_ops.data_reloc(4, 0, 0), 1);
	CHECK_U64(test_ops.data_reloc(4, 1, 0), 2);
	CHECK_U64(test_ops.data_reloc(2, 0, 0), 20);
	CHECK_U64(test_ops.data_reloc(2, 1, 0), 21);
	CHECK_U64(test_ops.data_reloc(1, 0, 0), 22);
	CHECK_U64(test_ops.data_reloc(1, 1, 0), 23);
	CHECK_U64(test_ops.data_reloc(4, 0, I386_MOD_GOTOFF), 9);
	CHECK_U64(test_ops.data_reloc(4, 1, I386_MOD_GOTOFF), 0);
	CHECK_U64(test_ops.data_reloc(2, 0, I386_MOD_GOTOFF), 0);
	CHECK_U64(test_ops.data_reloc(8, 0, 0), 0);
	CHECK_U64(test_ops.data_reloc(3, 0, 0), 0);
	CHECK_U64(test_ops.data_reloc(4, 0, I386_MOD_PLT), 0);
	CHECK_U64(test_ops.data_reloc(4, 0, I386_MOD_GOT), 0);
	CHECK_U64(test_ops.data_reloc(4, 0, I386_MOD_DTPOFF), 0);
	CHECK_U64(test_ops.data_reloc(4, 0, I386_MOD_INDNTPOFF), 0);

	/* The numbers of the modifiers, in either case, and the names that are none. */
	CHECK_U64(test_ops.modifier("PLT"), I386_MOD_PLT);
	CHECK_U64(test_ops.modifier("plt"), 1);
	CHECK_U64(test_ops.modifier("GOT"), 2);
	CHECK_U64(test_ops.modifier("GOTOFF"), 3);
	CHECK_U64(test_ops.modifier("NTPOFF"), 4);
	CHECK_U64(test_ops.modifier("gotntpoff"), 5);
	CHECK_U64(test_ops.modifier("indntpoff"), I386_MOD_INDNTPOFF);
	CHECK_U64(test_ops.modifier("INDNTPOFF"), 8);
	CHECK_U64(test_ops.modifier("TLSGD"), 6);
	CHECK_U64(test_ops.modifier("dtpoff"), 7);
	CHECK_U64(test_ops.modifier("GOTPCREL"), 0);
	CHECK_U64(test_ops.modifier("tpoff"), 0);
	CHECK_U64(test_ops.modifier("tlsdesc"), 0);
	CHECK_U64(test_ops.modifier("PL"), 0);
	CHECK_U64(test_ops.modifier("PLTT"), 0);
	CHECK_U64(test_ops.modifier("GOTO"), 0);
	CHECK_U64(test_ops.modifier(""), 0);

	/* The target directive hook: the four modes handled, the Intel syntax refused, any other directive left to the core. */
	open_diagnostic_stream();
	zc_diag_init(&diag, "test_i386_enc", diagnostic_stream);
	memset(&ctx, 0, sizeof(ctx));
	ctx.diag = &diag;
	count = (unsigned)diag.error_count;
	CHECK_I64(test_ops.directive(&ctx, "code32", NULL), 1);
	CHECK_I64(test_ops.directive(&ctx, "code16", NULL), 1);
	CHECK_I64(test_ops.directive(&ctx, "code16gcc", NULL), 1);
	CHECK_I64(test_ops.directive(&ctx, "code64", NULL), 1);
	CHECK_U64(diag.error_count, count);
	CHECK_I64(test_ops.directive(&ctx, "intel_syntax", NULL), -1);
	CHECK_U64(diag.error_count, count + 1);
	count = (unsigned)diag.error_count;
	CHECK_I64(test_ops.directive(&ctx, "text", NULL), 0);
	CHECK_I64(test_ops.directive(&ctx, "code", NULL), 0);
	CHECK_I64(test_ops.directive(&ctx, ".code32", NULL), 0);
	CHECK_I64(test_ops.directive(&ctx, "code16g", NULL), 0);
	CHECK_U64(diag.error_count, count);
}

/*
 * The first spelling of each condition code in the canonical text, from the manual's list of the sixteen codes.
 *
 * Values referenced: [SDM2] Vol.2 Appendix B.1.4.7, Table B-10.
 */
static const char *const canonical_names[16] = {
	"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"
};

/* Checks the canonical text of instructions against the rules of the text. */
static void
test_enc_format(void)
{
	struct i386_asm_inst inst;
	struct i386_asm_operand none;
	char text[TEXT_SIZE];
	char name[32];
	char expected_text[64];
	char small[8];
	unsigned index;
	int status;

	none = op_none();

	/* Registers of each size, and the high byte registers. */
	check_format("movl", 0, 2, op_reg(I386_EAX, 4), op_reg(I386_EBX, 4), none, "movl\t%eax, %ebx", 1);
	check_format("movw", 0, 2, op_reg(I386_ESI, 2), op_reg(I386_EDI, 2), none, "movw\t%si, %di", 1);
	check_format("movb", 0, 2, op_high(I386_EAX), op_reg(I386_EBX, 1), none, "movb\t%ah, %bl", 1);
	check_format("movb", 0, 2, op_reg(I386_EAX, 1), op_high(I386_EBX), none, "movb\t%al, %bh", 1);

	/* Immediates: decimal, with a sign. */
	check_format("movl", 0, 2, op_imm(5), op_reg(I386_EAX, 4), none, "movl\t$5, %eax", 1);
	check_format("movl", 0, 2, op_imm(-5), op_reg(I386_EAX, 4), none, "movl\t$-5, %eax", 1);
	check_format("addl", 0, 2, op_imm(-129), op_mem(I386_EBX, CG_REG_NONE, 1, 4), none, "addl\t$-129, 4(%ebx)", 1);
	check_format("int", 0, 1, op_imm(128), none, none, "int\t$128", 1);
	check_format("pushl", 0, 1, op_imm(0), none, none, "pushl\t$0", 1);

	/* Memory: the displacement is left out when 0 and a register is present, and is written for a bare address. */
	check_format("movl", 0, 2, op_mem(I386_EAX, CG_REG_NONE, 1, 0), op_reg(I386_EBX, 4), none, "movl\t(%eax), %ebx", 1);
	check_format("movl", 0, 2, op_mem(I386_ESP, CG_REG_NONE, 1, 8), op_reg(I386_ECX, 4), none, "movl\t8(%esp), %ecx", 1);
	check_format("movl", 0, 2, op_mem(I386_EBP, CG_REG_NONE, 1, -4), op_reg(I386_EDX, 4), none, "movl\t-4(%ebp), %edx", 1);
	check_format("movl", 0, 2, op_mem(CG_REG_NONE, CG_REG_NONE, 1, 0), op_reg(I386_EAX, 4), none, "movl\t0, %eax", 1);
	check_format("movl", 0, 2, op_mem(CG_REG_NONE, CG_REG_NONE, 1, 4096), op_reg(I386_EAX, 4), none, "movl\t4096, %eax", 1);
	check_format("movl", 0, 2, op_mem(I386_EAX, I386_EBX, 1, 0), op_reg(I386_ECX, 4), none, "movl\t(%eax,%ebx,1), %ecx", 1);
	check_format("movl", 0, 2, op_mem(I386_EAX, I386_EBX, 4, 4), op_reg(I386_ECX, 4), none, "movl\t4(%eax,%ebx,4), %ecx", 1);
	check_format("movl", 0, 2, op_mem(CG_REG_NONE, I386_EBX, 8, 0), op_reg(I386_ECX, 4), none, "movl\t(,%ebx,8), %ecx", 1);
	check_format("movl", 0, 2, op_mem(CG_REG_NONE, I386_EBX, 2, 16), op_reg(I386_ECX, 4), none, "movl\t16(,%ebx,2), %ecx", 1);
	check_format("movl", 0, 2, op_target(256), op_reg(I386_ECX, 4), none, "movl\t256, %ecx", 1);

	/* The %gs segment is written before the address. */
	check_format("movl", 0, 2, op_mem(CG_REG_NONE, CG_REG_NONE, 1, 0), op_reg(I386_EAX, 4), none, "movl\t0, %eax", 1);
	inst.op[0] = op_mem(CG_REG_NONE, CG_REG_NONE, 1, 0);
	inst.op[0].segment = I386_SEGMENT_GS;
	check_format("movl", 0, 2, inst.op[0], op_reg(I386_EAX, 4), none, "movl\t%gs:0, %eax", 1);
	inst.op[0] = op_mem(I386_EAX, CG_REG_NONE, 1, 0);
	inst.op[0].segment = I386_SEGMENT_GS;
	check_format("movl", 0, 2, inst.op[0], op_reg(I386_EBX, 4), none, "movl\t%gs:(%eax), %ebx", 1);
	inst.op[0] = op_mem(CG_REG_NONE, I386_EAX, 4, 8);
	inst.op[0].segment = I386_SEGMENT_GS;
	check_format("movl", 0, 2, inst.op[0], op_reg(I386_EBX, 4), none, "movl\t%gs:8(,%eax,4), %ebx", 1);

	/* The six segments, each written before the address. */
	for (index = 0;
	     index < 6;
	     index++) {
		inst.op[0] = op_mem(I386_EAX, CG_REG_NONE, 1, 4);
		inst.op[0].segment = I386_SEGMENT_ES + index;
		sprintf(expected_text, "movl\t%%%s:4(%%eax), %%ebx", segment_names[index]);
		check_format("movl", 0, 2, inst.op[0], op_reg(I386_EBX, 4), none, expected_text, 1);
	}

	/* A memory operand of 16-bit registers is written with their 16-bit names. */
	inst.op[0] = op_mem(I386_EBX, I386_ESI, 1, 4);
	inst.op[0].addr_bits = 16;
	check_format("movw", 0, 2, inst.op[0], op_reg(I386_ECX, 2), none, "movw\t4(%bx,%si,1), %cx", 1);
	inst.op[0] = op_mem(I386_EBP, CG_REG_NONE, 1, 0);
	inst.op[0].addr_bits = 16;
	check_format("movw", 0, 2, inst.op[0], op_reg(I386_ECX, 2), none, "movw\t(%bp), %cx", 1);
	inst.op[0] = op_mem(I386_EDI, CG_REG_NONE, 1, 300);
	inst.op[0].addr_bits = 16;
	inst.op[0].segment = I386_SEGMENT_FS;
	check_format("movl", 0, 2, inst.op[0], op_reg(I386_ECX, 4), none, "movl\t%fs:300(%di), %ecx", 1);

	/* The segment registers and the control registers are written by their names, whatever instruction takes them. */
	for (index = 0;
	     index < 6;
	     index++) {
		inst.op[0] = op_none();
		inst.op[0].kind = I386_OPD_SREG;
		inst.op[0].reg = index;
		sprintf(expected_text, "movw\t%%%s, %%cx", segment_names[index]);
		check_format("movw", 0, 2, inst.op[0], op_reg(I386_ECX, 2), none, expected_text, 0);
	}
	inst.op[0] = op_none();
	inst.op[0].kind = I386_OPD_CREG;
	inst.op[0].reg = 3;
	check_format("movl", 0, 2, inst.op[0], op_reg(I386_EAX, 4), none, "movl\t%cr3, %eax", 0);

	/* The repeat prefixes are words of their own, as LOCK is. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "nop";
	inst.rep = 0xF3;
	status = i386_format_inst(&inst, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, "rep nop");
	inst.rep = 0xF2;
	status = i386_format_inst(&inst, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, "repne nop");

	/* No operand, no tab; one immediate. */
	check_format("ret", 0, 0, none, none, none, "ret", 1);
	check_format("leave", 0, 0, none, none, none, "leave", 1);
	check_format("cltd", 0, 0, none, none, none, "cltd", 1);
	check_format("nop", 0, 0, none, none, none, "nop", 1);
	check_format("ret", 0, 1, op_imm(8), none, none, "ret\t$8", 1);

	/* The prefix LOCK. */
	check_format("addl", 1, 2, op_reg(I386_EAX, 4), op_mem(I386_EBX, CG_REG_NONE, 1, 0), none, "lock addl\t%eax, (%ebx)", 1);
	check_format("cmpxchg8b", 1, 1, op_mem(I386_ESI, CG_REG_NONE, 1, 0), none, none, "lock cmpxchg8b\t(%esi)", 1);

	/* Condition names are written in their first spelling. */
	check_format("jz", 0, 1, op_target(6), none, none, "je\t.+6", 0);
	check_format("jne", 0, 1, op_target(6), none, none, "jne\t.+6", 0);
	check_format("jnae", 0, 1, op_target(-10), none, none, "jb\t.-10", 0);
	check_format("jpe", 0, 1, op_target(2), none, none, "jp\t.+2", 0);
	check_format("jg", 0, 1, op_target(130), none, none, "jg\t.+130", 0);
	check_format("setz", 0, 1, op_reg(I386_EAX, 1), none, none, "sete\t%al", 1);
	check_format("setnbe", 0, 1, op_high(I386_ECX), none, none, "seta\t%ch", 1);
	check_format("cmovzl", 0, 2, op_reg(I386_EAX, 4), op_reg(I386_EBX, 4), none, "cmovel\t%eax, %ebx", 1);
	check_format("cmovnll", 0, 2, op_mem(I386_ESI, CG_REG_NONE, 1, 4), op_reg(I386_EBX, 4), none, "cmovgel\t4(%esi), %ebx", 1);

	/* Every condition name, in jumps, sets and moves, is written with the first spelling of its code. */
	for (index = 0;
	     index < ZC_COUNTOF(condition_cases);
	     index++) {
		sprintf(name, "j%s", condition_cases[index].name);
		sprintf(expected_text, "j%s\t.+6", canonical_names[condition_cases[index].code]);
		check_format(name, 0, 1, op_target(6), none, none, expected_text, 0);
		sprintf(name, "set%s", condition_cases[index].name);
		sprintf(expected_text, "set%s\t%%al", canonical_names[condition_cases[index].code]);
		check_format(name, 0, 1, op_reg(I386_EAX, 1), none, none, expected_text, 1);
		sprintf(name, "cmov%sl", condition_cases[index].name);
		sprintf(expected_text, "cmov%sl\t%%ecx, %%eax", canonical_names[condition_cases[index].code]);
		check_format(name, 0, 2, op_reg(I386_ECX, 4), op_reg(I386_EAX, 4), none, expected_text, 1);
	}

	/* Calls and jumps: a relative target from the start of the instruction, and the star of an indirect one. */
	check_format("call", 0, 1, op_target(5), none, none, "call\t.+5", 0);
	check_format("jmp", 0, 1, op_target(-2), none, none, "jmp\t.-2", 0);

	/* A distance is read modulo 2^32 as a signed 32-bit number. */
	check_format("jmp", 0, 1, op_target(0x7FFFFFFF), none, none, "jmp\t.+2147483647", 0);
	check_format("jmp", 0, 1, op_target((int64_t)1 << 31), none, none, "jmp\t.-2147483648", 0);
	check_format("jmp", 0, 1, op_target(((int64_t)1 << 32) - 5), none, none, "jmp\t.-5", 0);
	check_format("jmp", 0, 1, op_target(-((int64_t)1 << 31) - 1), none, none, "jmp\t.+2147483647", 0);
	check_format("call", 0, 1, op_target(((int64_t)1 << 32) + 5), none, none, "call\t.+5", 0);
	inst.op[0] = op_reg(I386_EAX, 4);
	inst.op[0].indirect = 1;
	check_format("call", 0, 1, inst.op[0], none, none, "call\t*%eax", 1);
	inst.op[0] = op_mem(I386_EBX, CG_REG_NONE, 1, 8);
	inst.op[0].indirect = 1;
	check_format("jmp", 0, 1, inst.op[0], none, none, "jmp\t*8(%ebx)", 1);
	inst.op[0] = op_target(4096);
	inst.op[0].indirect = 1;
	check_format("jmp", 0, 1, inst.op[0], none, none, "jmp\t*4096", 1);

	/* The x87 registers and memory sizes. */
	check_format("fldl", 0, 1, op_mem(I386_EAX, CG_REG_NONE, 1, 0), none, none, "fldl\t(%eax)", 1);
	check_format("fld", 0, 1, op_st(1), none, none, "fld\t%st(1)", 1);
	check_format("fld", 0, 1, op_st(0), none, none, "fld\t%st", 1);
	check_format("fadd", 0, 2, op_st(1), op_st(0), none, "fadd\t%st(1), %st", 1);
	check_format("fadd", 0, 2, op_st(0), op_st(3), none, "fadd\t%st, %st(3)", 1);
	check_format("faddp", 0, 2, op_st(0), op_st(1), none, "faddp\t%st, %st(1)", 1);
	check_format("fucomip", 0, 2, op_st(1), op_st(0), none, "fucomip\t%st(1), %st", 1);
	check_format("fnstsw", 0, 1, op_reg(I386_EAX, 2), none, none, "fnstsw\t%ax", 1);
	check_format("fxch", 0, 0, none, none, none, "fxch", 1);

	/* Three operands. */
	check_format("imull", 0, 3, op_imm(5), op_reg(I386_ECX, 4), op_reg(I386_EAX, 4), "imull\t$5, %ecx, %eax", 1);
	check_format("shldl", 0, 3, op_imm(4), op_reg(I386_EDX, 4), op_reg(I386_EAX, 4), "shldl\t$4, %edx, %eax", 1);

	/* A symbol is written by its number: it has no name in the instruction. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movl";
	inst.operand_count = 2;
	inst.op[0] = op_imm(0);
	inst.op[0].expr.is_constant = 0;
	inst.op[0].expr.symbol = 7;
	inst.op[1] = op_reg(I386_EAX, 4);
	status = i386_format_inst(&inst, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, "movl\t$sym7, %eax");
	inst.op[0].expr.value = 8;
	status = i386_format_inst(&inst, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, "movl\t$sym7+8, %eax");
	inst.op[0].expr.value = -4;
	status = i386_format_inst(&inst, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, "movl\t$sym7-4, %eax");

	/* A text that does not fit: the text must hold the terminating NUL too. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "movl";
	inst.operand_count = 2;
	inst.op[0] = op_reg(I386_EAX, 4);
	inst.op[1] = op_reg(I386_EBX, 4);
	status = i386_format_inst(&inst, small, sizeof(small));
	CHECK_I64(status, -1);
	status = i386_format_inst(&inst, text, 0);
	CHECK_I64(status, -1);
	status = i386_format_inst(&inst, text, strlen("movl\t%eax, %ebx"));
	CHECK_I64(status, -1);
	status = i386_format_inst(&inst, text, strlen("movl\t%eax, %ebx") + 1);
	CHECK_I64(status, 0);
	CHECK_STR(text, "movl\t%eax, %ebx");
}

/* Checks that every mnemonic of the encoder has at least one worked vector. */
static void
test_enc_every_mnemonic_has_vector(void)
{
	static const char sizes[] = "bwl";
	char name[32];
	unsigned stem;
	unsigned size;
	unsigned index;

	/* The mnemonics with no size letter to add (and those whose letters are not all of b, w, l). */
	for (index = 0;
	     index < ZC_COUNTOF(plain_mnemonics);
	     index++)
		check_mnemonic_has_vector(plain_mnemonics[index]);

	/* The mnemonics that exist in the three sizes. */
	for (stem = 0;
	     stem < ZC_COUNTOF(sized_stems);
	     stem++) {
		for (size = 0;
		     size < 3;
		     size++) {
			sprintf(name, "%s%c", sized_stems[stem], sizes[size]);
			check_mnemonic_has_vector(name);
		}
	}

	/* The mnemonics that exist in the long size only. */
	for (stem = 0;
	     stem < ZC_COUNTOF(long_only_stems);
	     stem++) {
		sprintf(name, "%sl", long_only_stems[stem]);
		check_mnemonic_has_vector(name);
	}

	/* The conditional jumps are in the relocation vectors, one for each of the thirty names. */
	CHECK_U64(ZC_COUNTOF(jcc_reloc_vectors), ZC_COUNTOF(condition_cases));
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* The assembler core's target and operation table come first. */
	make_test_ops();

	/* Runs the tests in the order they are written. */
	test_enc_vectors();
	test_enc_modrm_sib();
	test_enc_relocs();
	test_enc_apply_fixup();
	test_enc_errors();
	test_enc_fill_and_data_reloc();
	test_enc_format();
	test_enc_every_mnemonic_has_vector();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_i386_enc");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
