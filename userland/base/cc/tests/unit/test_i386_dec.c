/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the independent i386 decoder.
 *
 * The decoder is written from the instruction set reference alone.  Its
 * tests are of four kinds.  The worked vectors give bytes worked out by hand
 * from the manual (the opcode maps of Appendix A and the ModRM and SIB
 * rules of Chapter 2.1.5) and the AT&T text they must decode to.  The short
 * forms are the encodings a compiler does not write that mean the same as a
 * form it does.  The refusal tests give byte strings outside the subset, and
 * every proper prefix of every worked vector, which must be refused without
 * reading past the end.  The random test decodes a million byte strings
 * under the sanitizers and checks what any decode must satisfy.
 *
 * The round trips join the decoder to the encoder.  One builds instructions
 * with random operands for every form of the encoder's instruction list,
 * writes their canonical text, assembles it, decodes the bytes and compares
 * the two texts, then assembles the decoder's text again and compares the
 * bytes.  The other decodes random bytes and assembles whatever decodes: the
 * bytes written back are the ones decoded, or one of the encodings the
 * encoder does not write, which are listed here with the bytes the encoder
 * writes for them.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "i386/i386.h"
#include "tests/i386dec.h"

/* The most bytes of one instruction (and of one vector). */
#define INSTRUCTION_SIZE	16

/* The most characters of the text of one instruction. */
#define TEXT_SIZE		256

/* How many random byte strings the random test decodes. */
#define RANDOM_CASES		1000000UL

/* How many worked vectors the table test needs at least. */
#define TABLE_MINIMUM		300UL

/* How many worked vectors the short-form test needs at least. */
#define SHORT_MINIMUM		30UL

/* How many refusals the refusal test needs at least. */
#define REJECT_MINIMUM		10UL

/*
 * One worked vector: bytes, and the text of the instruction they decode to, with how the manual gives them.
 */
struct dec_vector {
	const char *bytes;		/* hex bytes separated by spaces */
	const char *text;		/* the decoded instruction in AT&T text; NULL when the bytes must be refused */
	const char *derivation;		/* how the bytes follow from the manual */
};

/*
 * The instructions of the one-byte and two-byte maps and the x87 escapes, with the bytes worked out by hand.
 *
 * ModRM bytes are written mod:reg:rm in the derivations.  A register-direct ModRM D8 is 11:011:000, which is %ebx as reg and %eax as rm in 32 bits, %bx and %ax in 16 and %bl and %al in 8.
 *
 * Values referenced: [SDM2] Appendix A "Opcode Map" (A.3 Tables A-2 to A-4, A.4 Tables A-7 to A-14, Table A-6 for the groups), Chapter 2.1.5 Tables 2-2 and 2-3 (ModRM and SIB), Appendix B Table B-10 (the condition codes), and the page of each instruction.
 */
static const struct dec_vector table_vectors[] = {
	/* MOV between registers, bytes and 16 bits. */
	{ "89 D8", "movl\t%ebx, %eax", "89 /r MOV r/m32,r32; ModRM 11:011:000: reg ebx is the source, rm eax the destination" },
	{ "8B D8", "movl\t%eax, %ebx", "8B /r MOV r32,r/m32; ModRM 11:011:000: reg ebx is the destination, rm eax the source" },
	{ "88 D8", "movb\t%bl, %al", "88 /r MOV r/m8,r8; reg 011 is bl, rm 000 is al" },
	{ "8A E5", "movb\t%ch, %ah", "8A /r MOV r8,r/m8; ModRM 11:100:101: reg 100 is ah, rm 101 is ch" },
	{ "66 89 D8", "movw\t%bx, %ax", "66 is the operand-size prefix; 89 /r with 16-bit registers" },
	{ "89 E5", "movl\t%esp, %ebp", "89 /r; ModRM 11:100:101: reg esp, rm ebp" },
	{ "8B EC", "movl\t%esp, %ebp", "8B /r; ModRM 11:101:100: reg ebp is the destination, rm esp the source" },
	{ "89 C1", "movl\t%eax, %ecx", "89 /r; ModRM 11:000:001: reg eax, rm ecx" },

	/* MOV with a memory operand: the ModRM forms of Table 2-2. */
	{ "8B 00", "movl\t(%eax), %eax", "8B /r; ModRM 00:000:000: mod 00 rm 000 is [eax]" },
	{ "8B 03", "movl\t(%ebx), %eax", "ModRM 00:000:011: [ebx]" },
	{ "8B 45 08", "movl\t8(%ebp), %eax", "ModRM 01:000:101: mod 01 rm 101 is [ebp + disp8]; disp8 08" },
	{ "8B 45 F8", "movl\t-8(%ebp), %eax", "disp8 F8 is -8" },
	{ "89 45 FC", "movl\t%eax, -4(%ebp)", "89 /r; ModRM 01:000:101; disp8 FC is -4" },
	{ "8B 45 00", "movl\t(%ebp), %eax", "mod 00 rm 101 is a lone disp32, so [ebp] is written mod 01 with disp8 0; a zero displacement is not written" },
	{ "8B 45 7F", "movl\t127(%ebp), %eax", "disp8 7F is the largest, 127" },
	{ "8B 45 80", "movl\t-128(%ebp), %eax", "disp8 80 is the smallest, -128" },
	{ "8B 85 80 00 00 00", "movl\t128(%ebp), %eax", "ModRM 10:000:101: [ebp + disp32]; 00000080 is 128" },
	{ "8B 85 7F FF FF FF", "movl\t-129(%ebp), %eax", "disp32 FFFFFF7F is -129" },
	{ "8B 80 00 00 00 00", "movl\t(%eax), %eax", "ModRM 10:000:000: disp32 0 is not written" },
	{ "8B 40 00", "movl\t(%eax), %eax", "ModRM 01:000:000: disp8 0 is not written" },
	{ "8B 05 78 56 34 12", "movl\t305419896, %eax", "ModRM 00:000:101: mod 00 rm 101 is disp32 alone; 12345678 is 305419896" },
	{ "8B 05 00 00 00 00", "movl\t0, %eax", "disp32 alone is written even when it is zero" },
	{ "8B 05 FC FF FF FF", "movl\t-4, %eax", "disp32 FFFFFFFC is -4" },
	{ "8B 0D 00 00 00 80", "movl\t-2147483648, %ecx", "ModRM 00:001:101; disp32 80000000 is -2147483648" },
	{ "8B 1D FF FF FF 7F", "movl\t2147483647, %ebx", "ModRM 00:011:101; disp32 7FFFFFFF" },
	{ "8B 04 24", "movl\t(%esp), %eax", "ModRM 00:000:100: rm 100 means a SIB byte; SIB 00:100:100: index 100 is none, base esp" },
	{ "8B 44 24 04", "movl\t4(%esp), %eax", "ModRM 01:000:100; SIB 24; disp8 04" },
	{ "8B 84 24 00 01 00 00", "movl\t256(%esp), %eax", "ModRM 10:000:100; SIB 24; disp32 00000100 is 256" },
	{ "8B 54 24 FC", "movl\t-4(%esp), %edx", "ModRM 01:010:100: reg edx; SIB 24; disp8 FC" },
	{ "8B 74 24 08", "movl\t8(%esp), %esi", "ModRM 01:110:100: reg esi" },
	{ "8B 3C 24", "movl\t(%esp), %edi", "ModRM 00:111:100: reg edi" },
	{ "8B 5D FC", "movl\t-4(%ebp), %ebx", "ModRM 01:011:101: reg ebx" },
	{ "8B C1", "movl\t%ecx, %eax", "ModRM 11:000:001: register direct, reg eax, rm ecx" },
	{ "8B 04 25 10 00 00 00", "movl\t16, %eax", "SIB 00:100:101: no index, base 101 with mod 00 means no base and disp32 (10 is 16)" },
	{ "8B 04 85 00 00 00 00", "movl\t(,%eax,4), %eax", "SIB 10:000:101: scale 4, index eax, no base, disp32 0" },
	{ "8B 04 8D 78 56 34 12", "movl\t305419896(,%ecx,4), %eax", "SIB 10:001:101: scale 4, index ecx, no base, disp32 12345678" },
	{ "8B 04 08", "movl\t(%eax,%ecx,1), %eax", "SIB 00:001:000: scale 1, index ecx, base eax" },
	{ "8B 04 48", "movl\t(%eax,%ecx,2), %eax", "SIB 01:001:000: scale field 01 is 2" },
	{ "8B 04 88", "movl\t(%eax,%ecx,4), %eax", "SIB 10:001:000: scale field 10 is 4" },
	{ "8B 04 C8", "movl\t(%eax,%ecx,8), %eax", "SIB 11:001:000: scale field 11 is 8" },
	{ "8B 04 20", "movl\t(%eax), %eax", "SIB 00:100:000: index 100 is no index, base eax" },
	{ "8B 04 60", "movl\t(%eax), %eax", "SIB 01:100:000: index 100 is no index, so the scale 2 is not used" },
	{ "8B 04 E0", "movl\t(%eax), %eax", "SIB 11:100:000: no index, scale 8 not used" },
	{ "8B 04 28", "movl\t(%eax,%ebp,1), %eax", "SIB 00:101:000: index ebp, base eax" },
	{ "8B 04 0C", "movl\t(%esp,%ecx,1), %eax", "SIB 00:001:100: index ecx, base esp" },
	{ "8B 04 BC", "movl\t(%esp,%edi,4), %eax", "SIB 10:111:100: scale 4, index edi, base esp" },
	{ "8B 44 88 10", "movl\t16(%eax,%ecx,4), %eax", "ModRM 01:000:100; SIB 10:001:000; disp8 10 is 16" },
	{ "8B 84 88 00 01 00 00", "movl\t256(%eax,%ecx,4), %eax", "ModRM 10:000:100; SIB 88; disp32 00000100" },
	{ "8B 44 8D 08", "movl\t8(%ebp,%ecx,4), %eax", "SIB 10:001:101 with mod 01: base ebp with disp8 08" },
	{ "8B 44 25 00", "movl\t(%ebp), %eax", "SIB 00:100:101 with mod 01: no index, base ebp, disp8 0 is not written" },
	{ "8B 84 B3 80 00 00 00", "movl\t128(%ebx,%esi,4), %eax", "ModRM 10:000:100; SIB 10:110:011: index esi, base ebx; disp32 128" },
	{ "8B 04 AB", "movl\t(%ebx,%ebp,4), %eax", "SIB 10:101:011: index ebp, base ebx" },
	{ "8B 04 F8", "movl\t(%eax,%edi,8), %eax", "SIB 11:111:000: index edi, scale 8" },
	{ "65 8B 05 00 00 00 00", "movl\t%gs:0, %eax", "65 is the GS override; ModRM 00:000:101 disp32 0 is written as 0" },
	{ "65 8B 00", "movl\t%gs:(%eax), %eax", "GS override with [eax]" },
	{ "65 8B 80 FC FF FF FF", "movl\t%gs:-4(%eax), %eax", "GS override with disp32 FFFFFFFC" },
	{ "65 89 45 08", "movl\t%eax, %gs:8(%ebp)", "89 /r with GS: store to [ebp + 8]" },

	/* MOV with an immediate. */
	{ "C7 00 78 56 34 12", "movl\t$305419896, (%eax)", "C7 /0 id: ModRM 00:000:000; the immediate follows the ModRM byte" },
	{ "C7 45 FC 00 00 00 00", "movl\t$0, -4(%ebp)", "C7 /0 id with disp8 FC then imm32 0" },
	{ "C7 C0 FF FF FF FF", "movl\t$-1, %eax", "C7 /0 with ModRM C0 (11:000:000); imm32 FFFFFFFF is -1" },
	{ "C6 00 7F", "movb\t$127, (%eax)", "C6 /0 ib: 7F" },
	{ "C6 00 80", "movb\t$-128, (%eax)", "C6 /0 ib: 80 is -128" },
	{ "C6 45 FF 00", "movb\t$0, -1(%ebp)", "C6 /0 ib with disp8 FF" },
	{ "66 C7 00 34 12", "movw\t$4660, (%eax)", "66 C7 /0 iw: 1234 is 4660" },
	{ "66 C7 00 FF FF", "movw\t$-1, (%eax)", "iw FFFF is -1" },
	{ "B8 78 56 34 12", "movl\t$305419896, %eax", "B8+rd id: B8 is eax" },
	{ "B9 01 00 00 00", "movl\t$1, %ecx", "B9 is ecx" },
	{ "BA 02 00 00 00", "movl\t$2, %edx", "BA is edx" },
	{ "BB 00 00 00 80", "movl\t$-2147483648, %ebx", "BB is ebx; imm32 80000000" },
	{ "BC 00 10 00 00", "movl\t$4096, %esp", "BC is esp" },
	{ "BD 05 00 00 00", "movl\t$5, %ebp", "BD is ebp" },
	{ "BE FF FF FF FF", "movl\t$-1, %esi", "BE is esi" },
	{ "BF FF FF FF 7F", "movl\t$2147483647, %edi", "BF is edi; imm32 7FFFFFFF" },
	{ "B0 FF", "movb\t$-1, %al", "B0+rb ib: B0 is al" },
	{ "B3 7F", "movb\t$127, %bl", "B3 is bl" },
	{ "B4 01", "movb\t$1, %ah", "B4 is ah (register 4 of the byte registers)" },
	{ "B7 05", "movb\t$5, %bh", "B7 is bh" },
	{ "66 B8 01 00", "movw\t$1, %ax", "66 B8+rw iw" },
	{ "66 B9 FF FF", "movw\t$-1, %cx", "66 B9 iw: FFFF is -1" },

	/* LEA. */
	{ "8D 45 08", "leal\t8(%ebp), %eax", "8D /r LEA r32,m: ModRM 01:000:101" },
	{ "8D 83 FC FF FF FF", "leal\t-4(%ebx), %eax", "ModRM 10:000:011: [ebx + disp32]; FFFFFFFC is -4" },
	{ "8D 04 8D 00 00 00 00", "leal\t(,%ecx,4), %eax", "SIB 10:001:101 with mod 00: no base, disp32 0" },
	{ "8D 04 40", "leal\t(%eax,%eax,2), %eax", "SIB 01:000:000: scale 2, index eax, base eax" },
	{ "8D 14 49", "leal\t(%ecx,%ecx,2), %edx", "ModRM 00:010:100: reg edx; SIB 01:001:001" },
	{ "8D 74 26 00", "leal\t(%esi), %esi", "ModRM 01:110:100: reg esi; SIB 00:100:110: no index, base esi; disp8 0" },
	{ "8D 4C 24 04", "leal\t4(%esp), %ecx", "ModRM 01:001:100: reg ecx; SIB 24; disp8 04" },
	{ "8D 05 00 10 00 00", "leal\t4096, %eax", "ModRM 00:000:101: disp32 1000 is 4096" },

	/* ADD, OR, ADC, SBB, AND, SUB, XOR, CMP: the four register and memory forms of each. */
	{ "00 D8", "addb\t%bl, %al", "00 /r ADD r/m8,r8; ModRM D8" },
	{ "01 D8", "addl\t%ebx, %eax", "01 /r ADD r/m32,r32" },
	{ "02 D8", "addb\t%al, %bl", "02 /r ADD r8,r/m8: reg bl is the destination" },
	{ "03 D8", "addl\t%eax, %ebx", "03 /r ADD r32,r/m32" },
	{ "08 D8", "orb\t%bl, %al", "08 /r OR r/m8,r8" },
	{ "09 D8", "orl\t%ebx, %eax", "09 /r OR r/m32,r32" },
	{ "0A D8", "orb\t%al, %bl", "0A /r OR r8,r/m8" },
	{ "0B D8", "orl\t%eax, %ebx", "0B /r OR r32,r/m32" },
	{ "10 D8", "adcb\t%bl, %al", "10 /r ADC r/m8,r8" },
	{ "11 D8", "adcl\t%ebx, %eax", "11 /r ADC r/m32,r32" },
	{ "12 D8", "adcb\t%al, %bl", "12 /r ADC r8,r/m8" },
	{ "13 D8", "adcl\t%eax, %ebx", "13 /r ADC r32,r/m32" },
	{ "18 D8", "sbbb\t%bl, %al", "18 /r SBB r/m8,r8" },
	{ "19 D8", "sbbl\t%ebx, %eax", "19 /r SBB r/m32,r32" },
	{ "1A D8", "sbbb\t%al, %bl", "1A /r SBB r8,r/m8" },
	{ "1B D8", "sbbl\t%eax, %ebx", "1B /r SBB r32,r/m32" },
	{ "20 D8", "andb\t%bl, %al", "20 /r AND r/m8,r8" },
	{ "21 D8", "andl\t%ebx, %eax", "21 /r AND r/m32,r32" },
	{ "22 D8", "andb\t%al, %bl", "22 /r AND r8,r/m8" },
	{ "23 D8", "andl\t%eax, %ebx", "23 /r AND r32,r/m32" },
	{ "28 D8", "subb\t%bl, %al", "28 /r SUB r/m8,r8" },
	{ "29 D8", "subl\t%ebx, %eax", "29 /r SUB r/m32,r32" },
	{ "2A D8", "subb\t%al, %bl", "2A /r SUB r8,r/m8" },
	{ "2B D8", "subl\t%eax, %ebx", "2B /r SUB r32,r/m32" },
	{ "30 D8", "xorb\t%bl, %al", "30 /r XOR r/m8,r8" },
	{ "31 D8", "xorl\t%ebx, %eax", "31 /r XOR r/m32,r32" },
	{ "32 D8", "xorb\t%al, %bl", "32 /r XOR r8,r/m8" },
	{ "33 D8", "xorl\t%eax, %ebx", "33 /r XOR r32,r/m32" },
	{ "38 D8", "cmpb\t%bl, %al", "38 /r CMP r/m8,r8" },
	{ "39 D8", "cmpl\t%ebx, %eax", "39 /r CMP r/m32,r32" },
	{ "3A D8", "cmpb\t%al, %bl", "3A /r CMP r8,r/m8" },
	{ "3B D8", "cmpl\t%eax, %ebx", "3B /r CMP r32,r/m32" },
	{ "31 ED", "xorl\t%ebp, %ebp", "31 /r; ModRM 11:101:101: reg ebp, rm ebp" },
	{ "29 C4", "subl\t%eax, %esp", "29 /r; ModRM 11:000:100: reg eax is the source, rm esp the destination" },
	{ "01 45 FC", "addl\t%eax, -4(%ebp)", "01 /r with a memory destination: ModRM 01:000:101, disp8 FC" },
	{ "03 45 08", "addl\t8(%ebp), %eax", "03 /r with a memory source" },
	{ "39 45 FC", "cmpl\t%eax, -4(%ebp)", "39 /r CMP r/m32,r32 with memory" },
	{ "3B 45 FC", "cmpl\t-4(%ebp), %eax", "3B /r CMP r32,r/m32 with memory" },
	{ "66 01 D8", "addw\t%bx, %ax", "66 01 /r: 16-bit ADD" },
	{ "66 3B 45 08", "cmpw\t8(%ebp), %ax", "66 3B /r" },

	/* ALU with an immediate: Group 1 (80, 81, 83), all eight operations. */
	{ "83 C0 05", "addl\t$5, %eax", "83 /0 ib: ModRM 11:000:000; imm8 05" },
	{ "83 C8 05", "orl\t$5, %eax", "83 /1 ib: ModRM 11:001:000" },
	{ "83 D0 05", "adcl\t$5, %eax", "83 /2 ib: ModRM 11:010:000" },
	{ "83 D8 05", "sbbl\t$5, %eax", "83 /3 ib: ModRM 11:011:000" },
	{ "83 E0 05", "andl\t$5, %eax", "83 /4 ib: ModRM 11:100:000" },
	{ "83 E8 05", "subl\t$5, %eax", "83 /5 ib: ModRM 11:101:000" },
	{ "83 F0 05", "xorl\t$5, %eax", "83 /6 ib: ModRM 11:110:000" },
	{ "83 F8 05", "cmpl\t$5, %eax", "83 /7 ib: ModRM 11:111:000" },
	{ "83 C0 FF", "addl\t$-1, %eax", "imm8 FF sign-extended is -1" },
	{ "83 E0 F0", "andl\t$-16, %eax", "imm8 F0 sign-extended is -16" },
	{ "83 C0 7F", "addl\t$127, %eax", "imm8 7F" },
	{ "83 C0 80", "addl\t$-128, %eax", "imm8 80 sign-extended is -128" },
	{ "83 EC 08", "subl\t$8, %esp", "83 /5 ib: ModRM 11:101:100: rm esp" },
	{ "83 C4 08", "addl\t$8, %esp", "83 /0 ib: ModRM 11:000:100" },
	{ "83 E4 F0", "andl\t$-16, %esp", "83 /4 ib: ModRM 11:100:100" },
	{ "83 F8 00", "cmpl\t$0, %eax", "83 /7 ib 0" },
	{ "83 7D FC 00", "cmpl\t$0, -4(%ebp)", "83 /7 ib: ModRM 01:111:101; disp8 FC; imm8 00" },
	{ "83 45 08 01", "addl\t$1, 8(%ebp)", "83 /0: ModRM 01:000:101; disp8 08; imm8 01" },
	{ "83 00 01", "addl\t$1, (%eax)", "83 /0: ModRM 00:000:000" },
	{ "81 C0 00 01 00 00", "addl\t$256, %eax", "81 /0 id: imm32 00000100" },
	{ "81 C8 00 01 00 00", "orl\t$256, %eax", "81 /1 id" },
	{ "81 D0 00 01 00 00", "adcl\t$256, %eax", "81 /2 id" },
	{ "81 D8 00 01 00 00", "sbbl\t$256, %eax", "81 /3 id" },
	{ "81 E0 FF 00 00 00", "andl\t$255, %eax", "81 /4 id: imm32 000000FF" },
	{ "81 E8 00 01 00 00", "subl\t$256, %eax", "81 /5 id" },
	{ "81 F0 00 01 00 00", "xorl\t$256, %eax", "81 /6 id" },
	{ "81 F8 FF FF FF 7F", "cmpl\t$2147483647, %eax", "81 /7 id: 7FFFFFFF" },
	{ "81 F8 00 00 00 80", "cmpl\t$-2147483648, %eax", "81 /7 id: 80000000 is -2147483648" },
	{ "81 EC 00 10 00 00", "subl\t$4096, %esp", "81 /5 id: ModRM 11:101:100" },
	{ "81 45 FC 10 00 00 00", "addl\t$16, -4(%ebp)", "81 /0: ModRM 01:000:101; disp8 FC; imm32 10" },
	{ "81 7D 08 FF 00 00 00", "cmpl\t$255, 8(%ebp)", "81 /7: ModRM 01:111:101; disp8 08; imm32 FF" },
	{ "80 C0 05", "addb\t$5, %al", "80 /0 ib: ModRM 11:000:000" },
	{ "80 C8 05", "orb\t$5, %al", "80 /1 ib" },
	{ "80 D0 05", "adcb\t$5, %al", "80 /2 ib" },
	{ "80 D8 05", "sbbb\t$5, %al", "80 /3 ib" },
	{ "80 E0 05", "andb\t$5, %al", "80 /4 ib" },
	{ "80 E8 05", "subb\t$5, %al", "80 /5 ib" },
	{ "80 F0 05", "xorb\t$5, %al", "80 /6 ib" },
	{ "80 F8 05", "cmpb\t$5, %al", "80 /7 ib" },
	{ "80 C3 80", "addb\t$-128, %bl", "ModRM 11:000:011: bl; imm8 80 is -128" },
	{ "80 38 00", "cmpb\t$0, (%eax)", "80 /7 ib: ModRM 00:111:000" },
	{ "80 7D FF 7F", "cmpb\t$127, -1(%ebp)", "80 /7: ModRM 01:111:101; disp8 FF; imm8 7F" },
	{ "66 83 C0 01", "addw\t$1, %ax", "66 83 /0 ib: 16-bit operand, imm8 sign-extended to 16 bits" },
	{ "66 83 C0 FF", "addw\t$-1, %ax", "imm8 FF sign-extended is -1" },
	{ "66 81 C0 00 01", "addw\t$256, %ax", "66 81 /0 iw: imm16 0100" },
	{ "66 81 F8 FF FF", "cmpw\t$-1, %ax", "66 81 /7 iw: FFFF is -1" },

	/* The prefix lock with memory destinations. */
	{ "F0 01 18", "lock addl\t%ebx, (%eax)", "F0 is LOCK; 01 /r ADD r/m32,r32; ModRM 00:011:000" },
	{ "F0 83 00 01", "lock addl\t$1, (%eax)", "LOCK 83 /0 ib" },
	{ "F0 FF 00", "lock incl\t(%eax)", "LOCK FF /0" },
	{ "F0 FF 08", "lock decl\t(%eax)", "LOCK FF /1: ModRM 00:001:000" },
	{ "F0 FE 00", "lock incb\t(%eax)", "LOCK FE /0" },
	{ "F0 FE 08", "lock decb\t(%eax)", "LOCK FE /1" },
	{ "F0 F7 18", "lock negl\t(%eax)", "LOCK F7 /3: ModRM 00:011:000" },
	{ "F0 F7 10", "lock notl\t(%eax)", "LOCK F7 /2: ModRM 00:010:000" },
	{ "F0 09 18", "lock orl\t%ebx, (%eax)", "LOCK 09 /r" },
	{ "F0 11 18", "lock adcl\t%ebx, (%eax)", "LOCK 11 /r" },
	{ "F0 19 18", "lock sbbl\t%ebx, (%eax)", "LOCK 19 /r" },
	{ "F0 21 18", "lock andl\t%ebx, (%eax)", "LOCK 21 /r" },
	{ "F0 29 18", "lock subl\t%ebx, (%eax)", "LOCK 29 /r" },
	{ "F0 31 18", "lock xorl\t%ebx, (%eax)", "LOCK 31 /r" },
	{ "F0 00 18", "lock addb\t%bl, (%eax)", "LOCK 00 /r" },
	{ "F0 81 28 00 01 00 00", "lock subl\t$256, (%eax)", "LOCK 81 /5 id: ModRM 00:101:000" },
	{ "F0 80 30 01", "lock xorb\t$1, (%eax)", "LOCK 80 /6 ib" },
	{ "F0 87 03", "lock xchgl\t%eax, (%ebx)", "LOCK 87 /r XCHG r/m32,r32: ModRM 00:000:011" },
	{ "F0 0F C1 18", "lock xaddl\t%ebx, (%eax)", "LOCK 0F C1 /r XADD" },
	{ "F0 0F C0 18", "lock xaddb\t%bl, (%eax)", "LOCK 0F C0 /r XADD r/m8,r8" },
	{ "F0 0F B1 0B", "lock cmpxchgl\t%ecx, (%ebx)", "LOCK 0F B1 /r CMPXCHG: ModRM 00:001:011" },
	{ "F0 0F B0 0B", "lock cmpxchgb\t%cl, (%ebx)", "LOCK 0F B0 /r" },
	{ "F0 0F C7 0B", "lock cmpxchg8b\t(%ebx)", "LOCK 0F C7 /1: ModRM 00:001:011" },
	{ "F0 0F C7 4D F8", "lock cmpxchg8b\t-8(%ebp)", "0F C7 /1: ModRM 01:001:101; disp8 F8" },
	{ "66 F0 01 18", "lock addw\t%bx, (%eax)", "66 and LOCK in either order" },
	{ "F0 66 01 18", "lock addw\t%bx, (%eax)", "LOCK then 66" },
	{ "F0 65 01 05 00 00 00 00", "lock addl\t%eax, %gs:0", "LOCK and the GS override on a lone disp32" },

	/* INC, DEC, NEG, NOT, MUL, IMUL, DIV, IDIV, TEST. */
	{ "FF C0", "incl\t%eax", "FF /0: ModRM 11:000:000" },
	{ "FF C3", "incl\t%ebx", "FF /0: ModRM 11:000:011" },
	{ "FF 45 FC", "incl\t-4(%ebp)", "FF /0: ModRM 01:000:101; disp8 FC" },
	{ "FF C8", "decl\t%eax", "FF /1: ModRM 11:001:000" },
	{ "FF 4D 08", "decl\t8(%ebp)", "FF /1: ModRM 01:001:101; disp8 08" },
	{ "FE C0", "incb\t%al", "FE /0: ModRM 11:000:000" },
	{ "FE C8", "decb\t%al", "FE /1: ModRM 11:001:000" },
	{ "FE C4", "incb\t%ah", "FE /0: rm 100 is ah" },
	{ "66 FF C0", "incw\t%ax", "66 FF /0" },
	{ "F7 D8", "negl\t%eax", "F7 /3: ModRM 11:011:000" },
	{ "F7 D0", "notl\t%eax", "F7 /2: ModRM 11:010:000" },
	{ "F7 E3", "mull\t%ebx", "F7 /4 MUL r/m32: ModRM 11:100:011" },
	{ "F7 EB", "imull\t%ebx", "F7 /5 IMUL r/m32: ModRM 11:101:011" },
	{ "F7 F3", "divl\t%ebx", "F7 /6 DIV: ModRM 11:110:011" },
	{ "F7 FB", "idivl\t%ebx", "F7 /7 IDIV: ModRM 11:111:011" },
	{ "F7 7D FC", "idivl\t-4(%ebp)", "F7 /7: ModRM 01:111:101; disp8 FC" },
	{ "F7 65 08", "mull\t8(%ebp)", "F7 /4: ModRM 01:100:101; disp8 08" },
	{ "F7 5D FC", "negl\t-4(%ebp)", "F7 /3: ModRM 01:011:101" },
	{ "F6 D8", "negb\t%al", "F6 /3 NEG r/m8" },
	{ "F6 D0", "notb\t%al", "F6 /2 NOT r/m8" },
	{ "F7 C0 78 56 34 12", "testl\t$305419896, %eax", "F7 /0 id TEST r/m32,imm32: ModRM 11:000:000" },
	{ "F7 45 FC 01 00 00 00", "testl\t$1, -4(%ebp)", "F7 /0: ModRM 01:000:101; disp8 FC; imm32 1" },
	{ "F6 C3 01", "testb\t$1, %bl", "F6 /0 ib: ModRM 11:000:011" },
	{ "F6 45 FF 80", "testb\t$-128, -1(%ebp)", "F6 /0 ib: imm8 80 is -128" },
	{ "66 F7 C0 01 00", "testw\t$1, %ax", "66 F7 /0 iw" },
	{ "85 C0", "testl\t%eax, %eax", "85 /r TEST r/m32,r32: ModRM 11:000:000" },
	{ "85 D8", "testl\t%ebx, %eax", "85 /r: reg ebx, rm eax" },
	{ "84 C0", "testb\t%al, %al", "84 /r TEST r/m8,r8" },
	{ "85 45 FC", "testl\t%eax, -4(%ebp)", "85 /r with memory" },
	{ "99", "cltd", "99 is CWD/CDQ; the 32-bit form sign-extends eax into edx" },

	/* IMUL in two and three operands. */
	{ "0F AF C3", "imull\t%ebx, %eax", "0F AF /r IMUL r32,r/m32: ModRM 11:000:011" },
	{ "0F AF 45 08", "imull\t8(%ebp), %eax", "0F AF /r with memory: ModRM 01:000:101" },
	{ "66 0F AF C3", "imulw\t%bx, %ax", "66 0F AF /r" },
	{ "69 C3 10 00 00 00", "imull\t$16, %ebx, %eax", "69 /r id IMUL r32,r/m32,imm32: ModRM 11:000:011" },
	{ "69 C3 00 00 00 80", "imull\t$-2147483648, %ebx, %eax", "imm32 80000000" },
	{ "6B C3 10", "imull\t$16, %ebx, %eax", "6B /r ib IMUL r32,r/m32,imm8" },
	{ "6B C3 F0", "imull\t$-16, %ebx, %eax", "imm8 F0 is -16" },
	{ "6B 45 FC 03", "imull\t$3, -4(%ebp), %eax", "6B /r ib with memory: ModRM 01:000:101" },
	{ "66 6B C3 05", "imulw\t$5, %bx, %ax", "66 6B /r ib" },
	{ "66 69 C3 34 12", "imulw\t$4660, %bx, %ax", "66 69 /r iw" },

	/* Shifts: Group 2 by an immediate, by CL and by one. */
	{ "C1 E0 02", "shll\t$2, %eax", "C1 /4 ib SHL: ModRM 11:100:000" },
	{ "C1 E8 1F", "shrl\t$31, %eax", "C1 /5 ib SHR: ModRM 11:101:000" },
	{ "C1 F8 1F", "sarl\t$31, %eax", "C1 /7 ib SAR: ModRM 11:111:000" },
	{ "C1 E3 04", "shll\t$4, %ebx", "C1 /4: ModRM 11:100:011" },
	{ "C1 E0 FF", "shll\t$255, %eax", "the count byte is unsigned" },
	{ "C1 65 FC 04", "shll\t$4, -4(%ebp)", "C1 /4: ModRM 01:100:101; disp8 FC; ib 04" },
	{ "C0 E0 03", "shlb\t$3, %al", "C0 /4 ib" },
	{ "C0 E8 03", "shrb\t$3, %al", "C0 /5 ib" },
	{ "C0 F8 03", "sarb\t$3, %al", "C0 /7 ib" },
	{ "66 C1 E0 02", "shlw\t$2, %ax", "66 C1 /4 ib" },
	{ "D3 E0", "shll\t%cl, %eax", "D3 /4 SHL r/m32,CL: ModRM 11:100:000" },
	{ "D3 E8", "shrl\t%cl, %eax", "D3 /5" },
	{ "D3 F8", "sarl\t%cl, %eax", "D3 /7" },
	{ "D3 65 FC", "shll\t%cl, -4(%ebp)", "D3 /4 with memory" },
	{ "D2 E0", "shlb\t%cl, %al", "D2 /4 SHL r/m8,CL" },
	{ "D2 E8", "shrb\t%cl, %al", "D2 /5 SHR r/m8,CL" },
	{ "D2 F8", "sarb\t%cl, %al", "D2 /7" },
	{ "0F A4 D8 05", "shldl\t$5, %ebx, %eax", "0F A4 /r ib SHLD r/m32,r32,imm8: ModRM 11:011:000: reg ebx, rm eax" },
	{ "0F AC D8 05", "shrdl\t$5, %ebx, %eax", "0F AC /r ib SHRD" },
	{ "0F A4 45 FC 03", "shldl\t$3, %eax, -4(%ebp)", "ModRM 01:000:101; disp8 FC; ib 03" },
	{ "66 0F A4 D8 05", "shldw\t$5, %bx, %ax", "66 0F A4 /r ib" },
	{ "0F AC C2 1F", "shrdl\t$31, %eax, %edx", "ModRM 11:000:010: reg eax, rm edx; ib 1F" },

	/* MOVZX, MOVSX. */
	{ "0F B6 C3", "movzbl\t%bl, %eax", "0F B6 /r MOVZX r32,r/m8: ModRM 11:000:011" },
	{ "0F B6 03", "movzbl\t(%ebx), %eax", "ModRM 00:000:011" },
	{ "0F B6 45 FF", "movzbl\t-1(%ebp), %eax", "ModRM 01:000:101; disp8 FF" },
	{ "0F B6 C4", "movzbl\t%ah, %eax", "rm 100 of a byte operand is ah" },
	{ "0F B7 C3", "movzwl\t%bx, %eax", "0F B7 /r MOVZX r32,r/m16: rm 011 is bx" },
	{ "0F B7 45 FE", "movzwl\t-2(%ebp), %eax", "0F B7 with memory" },
	{ "0F BE C3", "movsbl\t%bl, %eax", "0F BE /r MOVSX r32,r/m8" },
	{ "0F BE 03", "movsbl\t(%ebx), %eax", "0F BE with memory" },
	{ "0F BF C3", "movswl\t%bx, %eax", "0F BF /r MOVSX r32,r/m16" },
	{ "0F BF 45 FE", "movswl\t-2(%ebp), %eax", "0F BF with memory" },
	{ "66 0F B6 C3", "movzbw\t%bl, %ax", "66 0F B6 /r: 16-bit destination" },
	{ "66 0F BE C3", "movsbw\t%bl, %ax", "66 0F BE /r" },
	{ "66 0F BE 03", "movsbw\t(%ebx), %ax", "66 0F BE with memory" },
	{ "0F B6 F1", "movzbl\t%cl, %esi", "ModRM 11:110:001: reg esi, rm cl" },
	{ "0F BF FE", "movswl\t%si, %edi", "ModRM 11:111:110: reg edi, rm si" },

	/* SETcc, CMOVcc, Jcc rel8 and rel32: all sixteen conditions. */
	{ "0F 90 C0", "seto\t%al", "0F 90 SETO r/m8: ModRM 11:000:000" },
	{ "0F 91 C0", "setno\t%al", "0F 91 SETNO" },
	{ "0F 92 C0", "setb\t%al", "0F 92 SETB" },
	{ "0F 93 C0", "setae\t%al", "0F 93 SETAE (NB)" },
	{ "0F 94 C0", "sete\t%al", "0F 94 SETE" },
	{ "0F 95 C0", "setne\t%al", "0F 95 SETNE" },
	{ "0F 96 C0", "setbe\t%al", "0F 96 SETBE" },
	{ "0F 97 C0", "seta\t%al", "0F 97 SETA (NBE)" },
	{ "0F 98 C0", "sets\t%al", "0F 98 SETS" },
	{ "0F 99 C0", "setns\t%al", "0F 99 SETNS" },
	{ "0F 9A C0", "setp\t%al", "0F 9A SETP" },
	{ "0F 9B C0", "setnp\t%al", "0F 9B SETNP" },
	{ "0F 9C C0", "setl\t%al", "0F 9C SETL" },
	{ "0F 9D C0", "setge\t%al", "0F 9D SETGE (NL)" },
	{ "0F 9E C0", "setle\t%al", "0F 9E SETLE" },
	{ "0F 9F C0", "setg\t%al", "0F 9F SETG (NLE)" },
	{ "0F 94 C3", "sete\t%bl", "ModRM 11:000:011: rm bl" },
	{ "0F 94 C4", "sete\t%ah", "rm 100 of a byte operand is ah" },
	{ "0F 94 00", "sete\t(%eax)", "ModRM 00:000:000: memory" },
	{ "0F 95 45 FF", "setne\t-1(%ebp)", "ModRM 01:000:101; disp8 FF" },
	{ "0F 40 C3", "cmovol\t%ebx, %eax", "0F 40 CMOVO r32,r/m32: ModRM 11:000:011" },
	{ "0F 41 C3", "cmovnol\t%ebx, %eax", "0F 41 CMOVNO" },
	{ "0F 42 C3", "cmovbl\t%ebx, %eax", "0F 42 CMOVB" },
	{ "0F 43 C3", "cmovael\t%ebx, %eax", "0F 43 CMOVAE" },
	{ "0F 44 C3", "cmovel\t%ebx, %eax", "0F 44 CMOVE" },
	{ "0F 45 C3", "cmovnel\t%ebx, %eax", "0F 45 CMOVNE" },
	{ "0F 46 C3", "cmovbel\t%ebx, %eax", "0F 46 CMOVBE" },
	{ "0F 47 C3", "cmoval\t%ebx, %eax", "0F 47 CMOVA" },
	{ "0F 48 C3", "cmovsl\t%ebx, %eax", "0F 48 CMOVS" },
	{ "0F 49 C3", "cmovnsl\t%ebx, %eax", "0F 49 CMOVNS" },
	{ "0F 4A C3", "cmovpl\t%ebx, %eax", "0F 4A CMOVP" },
	{ "0F 4B C3", "cmovnpl\t%ebx, %eax", "0F 4B CMOVNP" },
	{ "0F 4C C3", "cmovll\t%ebx, %eax", "0F 4C CMOVL" },
	{ "0F 4D C3", "cmovgel\t%ebx, %eax", "0F 4D CMOVGE" },
	{ "0F 4E C3", "cmovlel\t%ebx, %eax", "0F 4E CMOVLE" },
	{ "0F 4F C3", "cmovgl\t%ebx, %eax", "0F 4F CMOVG" },
	{ "0F 44 45 08", "cmovel\t8(%ebp), %eax", "CMOVE with memory: ModRM 01:000:101" },
	{ "0F 4F F1", "cmovgl\t%ecx, %esi", "ModRM 11:110:001: reg esi, rm ecx" },
	{ "0F 80 10 00 00 00", "jo\t.+22", "0F 80 cd JO rel32: 6 bytes, displacement 16" },
	{ "0F 81 10 00 00 00", "jno\t.+22", "0F 81 JNO" },
	{ "0F 82 10 00 00 00", "jb\t.+22", "0F 82 JB" },
	{ "0F 83 10 00 00 00", "jae\t.+22", "0F 83 JAE" },
	{ "0F 84 10 00 00 00", "je\t.+22", "0F 84 JE" },
	{ "0F 85 10 00 00 00", "jne\t.+22", "0F 85 JNE" },
	{ "0F 86 10 00 00 00", "jbe\t.+22", "0F 86 JBE" },
	{ "0F 87 10 00 00 00", "ja\t.+22", "0F 87 JA" },
	{ "0F 88 10 00 00 00", "js\t.+22", "0F 88 JS" },
	{ "0F 89 10 00 00 00", "jns\t.+22", "0F 89 JNS" },
	{ "0F 8A 10 00 00 00", "jp\t.+22", "0F 8A JP" },
	{ "0F 8B 10 00 00 00", "jnp\t.+22", "0F 8B JNP" },
	{ "0F 8C 10 00 00 00", "jl\t.+22", "0F 8C JL" },
	{ "0F 8D 10 00 00 00", "jge\t.+22", "0F 8D JGE" },
	{ "0F 8E 10 00 00 00", "jle\t.+22", "0F 8E JLE" },
	{ "0F 8F 10 00 00 00", "jg\t.+22", "0F 8F JG" },
	{ "0F 84 00 00 00 00", "je\t.+6", "displacement 0: the target is the next instruction, 6 bytes on" },
	{ "0F 84 FA FF FF FF", "je\t.+0", "displacement FFFFFFFA is -6: the target is the instruction itself" },
	{ "0F 85 F0 FF FF FF", "jne\t.-10", "displacement -16: 6 - 16 = -10" },
	{ "0F 8F 00 01 00 00", "jg\t.+262", "displacement 00000100 is 256: 6 + 256" },
	{ "E9 FB FF FF 7F", "jmp\t.-2147483648", "E9 cd JMP rel32: 5 + 7FFFFFFB = 80000000, which is -2^31 as a signed 32-bit address" },
	{ "E9 FF FF FF 7F", "jmp\t.-2147483644", "5 + 7FFFFFFF = 80000004 modulo 2^32 is -(2^32 - 80000004) = -2147483644" },
	{ "E8 00 00 00 80", "call\t.-2147483643", "E8 cd CALL rel32: 5 + 80000000 = 80000005, which is -(2^32 - 80000005) = -2147483643" },
	{ "E8 FA FF FF 7F", "call\t.+2147483647", "5 + 7FFFFFFA = 7FFFFFFF, the largest signed 32-bit target" },
	{ "0F 8C 00 00 00 80", "jl\t.-2147483642", "displacement 80000000 is -2147483648: 6 - 2147483648" },
	{ "0F 8C FF FF FF 7F", "jl\t.-2147483643", "displacement 7FFFFFFF: 6 + 7FFFFFFF = 80000005, which wraps to -2147483643 as a signed 32-bit address" },

	/* CALL, JMP, RET, and the indirect forms. */
	{ "E8 00 00 00 00", "call\t.+5", "E8 cd CALL rel32: 5 bytes, displacement 0" },
	{ "E8 FB FF FF FF", "call\t.+0", "displacement FFFFFFFB is -5" },
	{ "E8 10 00 00 00", "call\t.+21", "displacement 16: 5 + 16" },
	{ "E8 00 FF FF FF", "call\t.-251", "displacement FFFFFF00 is -256: 5 - 256" },
	{ "E9 00 00 00 00", "jmp\t.+5", "E9 cd JMP rel32" },
	{ "E9 F6 FF FF FF", "jmp\t.-5", "displacement FFFFFFF6 is -10: 5 - 10" },
	{ "E9 00 01 00 00", "jmp\t.+261", "displacement 256: 5 + 256" },
	{ "FF D0", "call\t*%eax", "FF /2 CALL r/m32: ModRM 11:010:000" },
	{ "FF D3", "call\t*%ebx", "ModRM 11:010:011" },
	{ "FF 53 08", "call\t*8(%ebx)", "ModRM 01:010:011; disp8 08" },
	{ "FF 10", "call\t*(%eax)", "ModRM 00:010:000" },
	{ "FF 93 FC FF FF FF", "call\t*-4(%ebx)", "ModRM 10:010:011; disp32 FFFFFFFC" },
	{ "FF 15 78 56 34 12", "call\t*305419896", "ModRM 00:010:101: indirect through an absolute address" },
	{ "FF E0", "jmp\t*%eax", "FF /4 JMP r/m32: ModRM 11:100:000" },
	{ "FF 20", "jmp\t*(%eax)", "ModRM 00:100:000" },
	{ "FF 24 85 00 00 00 00", "jmp\t*(,%eax,4)", "ModRM 00:100:100; SIB 10:000:101: no base, disp32 0" },
	{ "FF 24 8D 40 30 20 10", "jmp\t*270544960(,%ecx,4)", "SIB 10:001:101; disp32 10203040 is 270544960" },
	{ "FF 65 FC", "jmp\t*-4(%ebp)", "ModRM 01:100:101" },
	{ "C3", "ret", "C3 RET" },
	{ "C2 08 00", "ret\t$8", "C2 iw RET imm16" },
	{ "C2 FF FF", "ret\t$65535", "the immediate is unsigned" },
	{ "C9", "leave", "C9 LEAVE" },

	/* PUSH and POP. */
	{ "50", "pushl\t%eax", "50+rd PUSH r32: 50 is eax" },
	{ "51", "pushl\t%ecx", "51 is ecx" },
	{ "52", "pushl\t%edx", "52 is edx" },
	{ "53", "pushl\t%ebx", "53 is ebx" },
	{ "54", "pushl\t%esp", "54 is esp" },
	{ "55", "pushl\t%ebp", "55 is ebp" },
	{ "56", "pushl\t%esi", "56 is esi" },
	{ "57", "pushl\t%edi", "57 is edi" },
	{ "58", "popl\t%eax", "58+rd POP r32" },
	{ "59", "popl\t%ecx", "59 is ecx" },
	{ "5A", "popl\t%edx", "5A is edx" },
	{ "5B", "popl\t%ebx", "5B is ebx" },
	{ "5C", "popl\t%esp", "5C is esp" },
	{ "5D", "popl\t%ebp", "5D is ebp" },
	{ "5E", "popl\t%esi", "5E is esi" },
	{ "5F", "popl\t%edi", "5F is edi" },
	{ "68 78 56 34 12", "pushl\t$305419896", "68 id PUSH imm32" },
	{ "68 FF FF FF FF", "pushl\t$-1", "imm32 FFFFFFFF is -1" },
	{ "6A 01", "pushl\t$1", "6A ib PUSH imm8, sign-extended" },
	{ "6A FF", "pushl\t$-1", "imm8 FF is -1" },
	{ "6A 7F", "pushl\t$127", "imm8 7F" },
	{ "6A 80", "pushl\t$-128", "imm8 80 is -128" },
	{ "FF 75 08", "pushl\t8(%ebp)", "FF /6 PUSH r/m32: ModRM 01:110:101; disp8 08" },
	{ "FF 30", "pushl\t(%eax)", "ModRM 00:110:000" },
	{ "FF F0", "pushl\t%eax", "FF /6 with ModRM 11:110:000: push of a register in the long form" },
	{ "FF 35 78 56 34 12", "pushl\t305419896", "ModRM 00:110:101: absolute address" },
	{ "8F 00", "popl\t(%eax)", "8F /0 POP r/m32: ModRM 00:000:000" },
	{ "8F 45 FC", "popl\t-4(%ebp)", "ModRM 01:000:101; disp8 FC" },
	{ "8F C0", "popl\t%eax", "8F /0 with ModRM 11:000:000" },

	/* Single instructions, XCHG, bswap, and the 486 and 586 instructions. */
	{ "90", "nop", "90 NOP" },
	{ "F4", "hlt", "F4 HLT" },
	{ "0F 0B", "ud2", "0F 0B UD2" },
	{ "CD 80", "int\t$128", "CD ib INT imm8: 80 is 128, written in decimal" },
	{ "CD 03", "int\t$3", "CD 03" },
	{ "CD FF", "int\t$255", "the immediate is unsigned" },
	{ "9E", "sahf", "9E SAHF" },
	{ "87 D8", "xchgl\t%ebx, %eax", "87 /r XCHG r/m32,r32: ModRM 11:011:000" },
	{ "86 D8", "xchgb\t%bl, %al", "86 /r XCHG r/m8,r8" },
	{ "87 03", "xchgl\t%eax, (%ebx)", "87 /r with memory: ModRM 00:000:011" },
	{ "87 45 FC", "xchgl\t%eax, -4(%ebp)", "87 /r: ModRM 01:000:101" },
	{ "0F C8", "bswapl\t%eax", "0F C8+rd BSWAP r32: C8 is eax" },
	{ "0F C9", "bswapl\t%ecx", "C9 is ecx" },
	{ "0F CA", "bswapl\t%edx", "CA is edx" },
	{ "0F CB", "bswapl\t%ebx", "CB is ebx" },
	{ "0F CC", "bswapl\t%esp", "CC is esp" },
	{ "0F CD", "bswapl\t%ebp", "CD is ebp" },
	{ "0F CE", "bswapl\t%esi", "CE is esi" },
	{ "0F CF", "bswapl\t%edi", "CF is edi" },
	{ "0F C0 D8", "xaddb\t%bl, %al", "0F C0 /r XADD r/m8,r8: ModRM 11:011:000" },
	{ "0F C1 D8", "xaddl\t%ebx, %eax", "0F C1 /r XADD r/m32,r32" },
	{ "0F C1 03", "xaddl\t%eax, (%ebx)", "0F C1 with memory: ModRM 00:000:011" },
	{ "0F C1 45 FC", "xaddl\t%eax, -4(%ebp)", "ModRM 01:000:101" },
	{ "66 0F C1 D8", "xaddw\t%bx, %ax", "66 0F C1 /r" },
	{ "0F B0 0B", "cmpxchgb\t%cl, (%ebx)", "0F B0 /r CMPXCHG r/m8,r8: ModRM 00:001:011" },
	{ "0F B1 0B", "cmpxchgl\t%ecx, (%ebx)", "0F B1 /r CMPXCHG r/m32,r32" },
	{ "0F B1 CA", "cmpxchgl\t%ecx, %edx", "ModRM 11:001:010: reg ecx, rm edx" },
	{ "0F B1 55 FC", "cmpxchgl\t%edx, -4(%ebp)", "ModRM 01:010:101" },
	{ "0F C7 0B", "cmpxchg8b\t(%ebx)", "0F C7 /1 CMPXCHG8B m64: ModRM 00:001:011" },
	{ "0F C7 4D F8", "cmpxchg8b\t-8(%ebp)", "ModRM 01:001:101; disp8 F8" },
	{ "0F C7 0C 24", "cmpxchg8b\t(%esp)", "ModRM 00:001:100; SIB 24" },
	{ "0F C7 0D 78 56 34 12", "cmpxchg8b\t305419896", "ModRM 00:001:101: absolute" },
	{ "65 0F C7 0B", "cmpxchg8b\t%gs:(%ebx)", "GS override with CMPXCHG8B" },

	/* x87: the memory forms, by escape byte and the nnn field of the ModRM byte. */
	{ "D8 00", "fadds\t(%eax)", "D8 /0 FADD m32fp: ModRM 00:000:000" },
	{ "D8 08", "fmuls\t(%eax)", "D8 /1 FMUL m32fp" },
	{ "D8 20", "fsubs\t(%eax)", "D8 /4 FSUB m32fp" },
	{ "D8 28", "fsubrs\t(%eax)", "D8 /5 FSUBR m32fp" },
	{ "D8 30", "fdivs\t(%eax)", "D8 /6 FDIV m32fp" },
	{ "D8 38", "fdivrs\t(%eax)", "D8 /7 FDIVR m32fp" },
	{ "D8 45 08", "fadds\t8(%ebp)", "D8 /0: ModRM 01:000:101; disp8 08" },
	{ "DC 00", "faddl\t(%eax)", "DC /0 FADD m64fp" },
	{ "DC 08", "fmull\t(%eax)", "DC /1 FMUL m64fp" },
	{ "DC 20", "fsubl\t(%eax)", "DC /4 FSUB m64fp" },
	{ "DC 28", "fsubrl\t(%eax)", "DC /5 FSUBR m64fp" },
	{ "DC 30", "fdivl\t(%eax)", "DC /6 FDIV m64fp" },
	{ "DC 38", "fdivrl\t(%eax)", "DC /7 FDIVR m64fp" },
	{ "DC 4D F8", "fmull\t-8(%ebp)", "DC /1: ModRM 01:001:101; disp8 F8" },
	{ "D9 00", "flds\t(%eax)", "D9 /0 FLD m32fp" },
	{ "D9 10", "fsts\t(%eax)", "D9 /2 FST m32fp" },
	{ "D9 18", "fstps\t(%eax)", "D9 /3 FSTP m32fp" },
	{ "D9 28", "fldcw\t(%eax)", "D9 /5 FLDCW m2byte" },
	{ "D9 38", "fnstcw\t(%eax)", "D9 /7 FNSTCW m2byte" },
	{ "D9 45 FC", "flds\t-4(%ebp)", "D9 /0: ModRM 01:000:101; disp8 FC" },
	{ "D9 5D FC", "fstps\t-4(%ebp)", "D9 /3: ModRM 01:011:101" },
	{ "D9 6D FE", "fldcw\t-2(%ebp)", "D9 /5: ModRM 01:101:101" },
	{ "D9 7D FE", "fnstcw\t-2(%ebp)", "D9 /7: ModRM 01:111:101" },
	{ "D9 05 78 56 34 12", "flds\t305419896", "D9 /0: ModRM 00:000:101: absolute" },
	{ "65 D9 05 00 00 00 00", "flds\t%gs:0", "GS override with an absolute operand" },
	{ "DD 00", "fldl\t(%eax)", "DD /0 FLD m64fp" },
	{ "DD 10", "fstl\t(%eax)", "DD /2 FST m64fp" },
	{ "DD 18", "fstpl\t(%eax)", "DD /3 FSTP m64fp" },
	{ "DD 38", "fnstsw\t(%eax)", "DD /7 FNSTSW m2byte" },
	{ "DD 45 F8", "fldl\t-8(%ebp)", "DD /0: ModRM 01:000:101; disp8 F8" },
	{ "DD 5D F8", "fstpl\t-8(%ebp)", "DD /3: ModRM 01:011:101" },
	{ "DD 55 F8", "fstl\t-8(%ebp)", "DD /2: ModRM 01:010:101" },
	{ "DB 00", "fildl\t(%eax)", "DB /0 FILD m32int" },
	{ "DB 18", "fistpl\t(%eax)", "DB /3 FISTP m32int" },
	{ "DB 45 FC", "fildl\t-4(%ebp)", "DB /0: ModRM 01:000:101" },
	{ "DB 5D FC", "fistpl\t-4(%ebp)", "DB /3: ModRM 01:011:101" },
	{ "DF 00", "filds\t(%eax)", "DF /0 FILD m16int" },
	{ "DF 18", "fistps\t(%eax)", "DF /3 FISTP m16int" },
	{ "DF 28", "fildll\t(%eax)", "DF /5 FILD m64int" },
	{ "DF 38", "fistpll\t(%eax)", "DF /7 FISTP m64int" },
	{ "DF 6D F8", "fildll\t-8(%ebp)", "DF /5: ModRM 01:101:101; disp8 F8" },
	{ "DF 7D F8", "fistpll\t-8(%ebp)", "DF /7: ModRM 01:111:101" },
	{ "DF 45 FE", "filds\t-2(%ebp)", "DF /0: ModRM 01:000:101" },
	{ "DF 5D FE", "fistps\t-2(%ebp)", "DF /3: ModRM 01:011:101" },
	{ "D8 04 24", "fadds\t(%esp)", "D8 /0 with ModRM 00:000:100 and SIB 24" },
	{ "DD 44 24 08", "fldl\t8(%esp)", "DD /0: ModRM 01:000:100; SIB 24; disp8 08" },
	{ "DD 04 C5 00 00 00 00", "fldl\t(,%eax,8)", "DD /0: ModRM 00:000:100; SIB 11:000:101: scale 8, no base, disp32 0" },

	/* x87: the register forms. */
	{ "D9 C0", "fld\t%st", "D9 C0+i FLD ST(i): C0 is ST(0), written %st" },
	{ "D9 C1", "fld\t%st(1)", "D9 C1 is ST(1)" },
	{ "D9 C2", "fld\t%st(2)", "D9 C2 is ST(2)" },
	{ "D9 C7", "fld\t%st(7)", "D9 C7 is ST(7)" },
	{ "D9 C8", "fxch\t%st", "D9 C8+i FXCH ST(i): C8 is ST(0)" },
	{ "D9 C9", "fxch\t%st(1)", "D9 C9 is ST(1)" },
	{ "D9 CF", "fxch\t%st(7)", "D9 CF is ST(7)" },
	{ "D9 E0", "fchs", "D9 E0 FCHS" },
	{ "D9 E1", "fabs", "D9 E1 FABS" },
	{ "D9 E8", "fld1", "D9 E8 FLD1" },
	{ "D9 EE", "fldz", "D9 EE FLDZ" },
	{ "DD D0", "fst\t%st", "DD D0+i FST ST(i): D0 is ST(0)" },
	{ "DD D1", "fst\t%st(1)", "DD D1 is ST(1)" },
	{ "DD D8", "fstp\t%st", "DD D8+i FSTP ST(i): D8 is ST(0)" },
	{ "DD D9", "fstp\t%st(1)", "DD D9 is ST(1)" },
	{ "DD DF", "fstp\t%st(7)", "DD DF is ST(7)" },
	{ "DD E0", "fucom\t%st", "DD E0+i FUCOM ST(i)" },
	{ "DD E1", "fucom\t%st(1)", "DD E1 is ST(1)" },
	{ "DD E8", "fucomp\t%st", "DD E8+i FUCOMP ST(i)" },
	{ "DD E9", "fucomp\t%st(1)", "DD E9 is ST(1)" },
	{ "DA E9", "fucompp", "DA E9 FUCOMPP" },
	{ "D8 D0", "fcom\t%st", "D8 D0+i FCOM ST(i)" },
	{ "D8 D1", "fcom\t%st(1)", "D8 D1 is ST(1)" },
	{ "D8 D8", "fcomp\t%st", "D8 D8+i FCOMP ST(i)" },
	{ "D8 D9", "fcomp\t%st(1)", "D8 D9 is ST(1)" },
	{ "DE D9", "fcompp", "DE D9 FCOMPP" },
	{ "D8 C0", "fadd\t%st, %st", "D8 C0+i FADD ST(0),ST(i): the source ST(i) is written first, the destination %st second" },
	{ "D8 C1", "fadd\t%st(1), %st", "D8 C1 is ST(1)" },
	{ "D8 C7", "fadd\t%st(7), %st", "D8 C7 is ST(7)" },
	{ "D8 C9", "fmul\t%st(1), %st", "D8 C8+i FMUL ST(0),ST(i)" },
	{ "D8 E1", "fsub\t%st(1), %st", "D8 E0+i FSUB ST(0),ST(i)" },
	{ "D8 E9", "fsubr\t%st(1), %st", "D8 E8+i FSUBR ST(0),ST(i)" },
	{ "D8 F1", "fdiv\t%st(1), %st", "D8 F0+i FDIV ST(0),ST(i)" },
	{ "D8 F9", "fdivr\t%st(1), %st", "D8 F8+i FDIVR ST(0),ST(i)" },
	{ "DC C1", "fadd\t%st, %st(1)", "DC C0+i FADD ST(i),ST(0): the destination is ST(i)" },
	{ "DC C9", "fmul\t%st, %st(1)", "DC C8+i FMUL ST(i),ST(0)" },
	{ "DC E1", "fsub\t%st, %st(1)", "DC E0+i is FSUBR ST(i),ST(0) in the manual; the GNU AT&T convention writes the reverse name, fsub" },
	{ "DC E9", "fsubr\t%st, %st(1)", "DC E8+i is FSUB ST(i),ST(0) in the manual; written fsubr" },
	{ "DC F1", "fdiv\t%st, %st(1)", "DC F0+i is FDIVR ST(i),ST(0) in the manual; written fdiv" },
	{ "DC F9", "fdivr\t%st, %st(1)", "DC F8+i is FDIV ST(i),ST(0) in the manual; written fdivr" },
	{ "DC C2", "fadd\t%st, %st(2)", "DC C2: ST(2)" },
	{ "DE C1", "faddp\t%st, %st(1)", "DE C0+i FADDP ST(i),ST(0)" },
	{ "DE C2", "faddp\t%st, %st(2)", "DE C2 is ST(2)" },
	{ "DE C9", "fmulp\t%st, %st(1)", "DE C8+i FMULP ST(i),ST(0)" },
	{ "DE E1", "fsubp\t%st, %st(1)", "DE E0+i is FSUBRP ST(i),ST(0) in the manual; written fsubp" },
	{ "DE E9", "fsubrp\t%st, %st(1)", "DE E8+i is FSUBP ST(i),ST(0) in the manual; written fsubrp" },
	{ "DE F1", "fdivp\t%st, %st(1)", "DE F0+i is FDIVRP ST(i),ST(0) in the manual; written fdivp" },
	{ "DE F9", "fdivrp\t%st, %st(1)", "DE F8+i is FDIVP ST(i),ST(0) in the manual; written fdivrp" },
	{ "DF E0", "fnstsw\t%ax", "DF E0 FNSTSW AX" },
	{ "DF E9", "fucomip\t%st(1), %st", "DF E8+i FUCOMIP ST,ST(i): the source ST(i) is written first" },
	{ "DF EA", "fucomip\t%st(2), %st", "DF EA is ST(2)" },
	{ "DF F1", "fcomip\t%st(1), %st", "DF F0+i FCOMIP ST,ST(i)" },
	{ "DF F2", "fcomip\t%st(2), %st", "DF F2 is ST(2)" }
};

/*
 * The encodings a compiler does not write that mean the same as an encodable form: the one-byte INC and DEC, the accumulator forms of the ALU operations and TEST, the shifts by one, the 8-bit jumps, and the short XCHG.
 *
 * Values referenced: [SDM2] Appendix A Table A-2 (40 to 4F, 04 to 3D, A8, A9, 70 to 7F, 90 to 97, EB), Table A-6 Group 2 (D0 to D3) and the pages of the instructions.
 */
static const struct dec_vector short_vectors[] = {
	/* INC and DEC of a register in one byte (40 to 4F). */
	{ "40", "incl\t%eax", "40+rd INC r32" },
	{ "41", "incl\t%ecx", "41 is ecx" },
	{ "43", "incl\t%ebx", "43 is ebx" },
	{ "47", "incl\t%edi", "47 is edi" },
	{ "48", "decl\t%eax", "48+rd DEC r32" },
	{ "4D", "decl\t%ebp", "4D is ebp" },
	{ "4F", "decl\t%edi", "4F is edi" },
	{ "66 40", "incw\t%ax", "66 40 INC r16" },
	{ "66 4B", "decw\t%bx", "66 4B DEC r16" },

	/* The accumulator forms of the eight ALU operations: opcode 8n + 4 with an 8-bit immediate and 8n + 5 with a 32-bit one. */
	{ "04 05", "addb\t$5, %al", "04 ib ADD AL,imm8" },
	{ "05 00 01 00 00", "addl\t$256, %eax", "05 id ADD EAX,imm32" },
	{ "0C FF", "orb\t$-1, %al", "0C ib OR AL,imm8: FF is -1" },
	{ "0D 78 56 34 12", "orl\t$305419896, %eax", "0D id OR EAX,imm32" },
	{ "14 7F", "adcb\t$127, %al", "14 ib ADC AL,imm8" },
	{ "15 FF FF FF FF", "adcl\t$-1, %eax", "15 id ADC EAX,imm32" },
	{ "1C 01", "sbbb\t$1, %al", "1C ib SBB AL,imm8" },
	{ "1D 01 00 00 00", "sbbl\t$1, %eax", "1D id SBB EAX,imm32" },
	{ "24 0F", "andb\t$15, %al", "24 ib AND AL,imm8" },
	{ "25 FF 00 00 00", "andl\t$255, %eax", "25 id AND EAX,imm32" },
	{ "2C 80", "subb\t$-128, %al", "2C ib SUB AL,imm8: 80 is -128" },
	{ "2D 00 10 00 00", "subl\t$4096, %eax", "2D id SUB EAX,imm32" },
	{ "34 AA", "xorb\t$-86, %al", "34 ib XOR AL,imm8: AA is -86" },
	{ "35 00 00 00 80", "xorl\t$-2147483648, %eax", "35 id XOR EAX,imm32" },
	{ "3C 00", "cmpb\t$0, %al", "3C ib CMP AL,imm8" },
	{ "3D FF 00 00 00", "cmpl\t$255, %eax", "3D id CMP EAX,imm32" },
	{ "66 05 34 12", "addw\t$4660, %ax", "66 05 iw ADD AX,imm16" },

	/* TEST with the accumulator. */
	{ "A8 01", "testb\t$1, %al", "A8 ib TEST AL,imm8" },
	{ "A9 00 01 00 00", "testl\t$256, %eax", "A9 id TEST EAX,imm32" },
	{ "66 A9 34 12", "testw\t$4660, %ax", "66 A9 iw TEST AX,imm16" },

	/* Shifts by one: D0 and D1, with the count written as $1. */
	{ "D1 E0", "shll\t$1, %eax", "D1 /4 SHL r/m32,1: ModRM 11:100:000" },
	{ "D1 E8", "shrl\t$1, %eax", "D1 /5 SHR r/m32,1" },
	{ "D1 F8", "sarl\t$1, %eax", "D1 /7 SAR r/m32,1" },
	{ "D0 E0", "shlb\t$1, %al", "D0 /4 SHL r/m8,1" },
	{ "D0 E8", "shrb\t$1, %al", "D0 /5 SHR r/m8,1" },
	{ "D0 F8", "sarb\t$1, %al", "D0 /7 SAR r/m8,1" },
	{ "D1 65 FC", "shll\t$1, -4(%ebp)", "D1 /4 with memory: ModRM 01:100:101; disp8 FC" },
	{ "66 D1 E0", "shlw\t$1, %ax", "66 D1 /4" },

	/* The 8-bit jumps: 70 to 7F and EB, with the target from the start of the instruction. */
	{ "70 10", "jo\t.+18", "70+cc cb Jcc rel8: 2 bytes, displacement 16" },
	{ "71 10", "jno\t.+18", "71 JNO" },
	{ "72 10", "jb\t.+18", "72 JB" },
	{ "73 10", "jae\t.+18", "73 JAE" },
	{ "74 05", "je\t.+7", "74 JE: 2 + 5" },
	{ "75 FE", "jne\t.+0", "75 JNE: displacement FE is -2" },
	{ "76 10", "jbe\t.+18", "76 JBE" },
	{ "77 10", "ja\t.+18", "77 JA" },
	{ "78 10", "js\t.+18", "78 JS" },
	{ "79 10", "jns\t.+18", "79 JNS" },
	{ "7A 10", "jp\t.+18", "7A JP" },
	{ "7B 10", "jnp\t.+18", "7B JNP" },
	{ "7C 10", "jl\t.+18", "7C JL" },
	{ "7D 10", "jge\t.+18", "7D JGE" },
	{ "7E 7F", "jle\t.+129", "7E JLE: displacement 7F, the largest" },
	{ "7F F0", "jg\t.-14", "7F JG: displacement F0 is -16: 2 - 16" },
	{ "70 80", "jo\t.-126", "displacement 80 is -128: 2 - 128" },
	{ "EB 00", "jmp\t.+2", "EB cb JMP rel8" },
	{ "EB FE", "jmp\t.+0", "EB FE jumps to itself" },
	{ "EB 80", "jmp\t.-126", "displacement -128" },
	{ "EB 7F", "jmp\t.+129", "displacement 127" },

	/* The short XCHG with the accumulator (91 to 97). */
	{ "91", "xchgl\t%ecx, %eax", "91 XCHG EAX,r32: 91 is ecx; the register is written first, as the reg operand of 87 /r is" },
	{ "93", "xchgl\t%ebx, %eax", "93 is ebx; the same text as 87 D8" },
	{ "97", "xchgl\t%edi, %eax", "97 is edi" },
	{ "66 91", "xchgw\t%cx, %ax", "66 91 XCHG AX,r16" },

	/* The accumulator and an absolute address (A0 to A3), and the breakpoint. */
	{ "A0 78 56 34 12", "movb\t305419896, %al", "A0 MOV AL,moffs8: the offset is a 32-bit address" },
	{ "A1 78 56 34 12", "movl\t305419896, %eax", "A1 MOV eAX,moffs32" },
	{ "A2 FC FF FF FF", "movb\t%al, -4", "A2 MOV moffs8,AL: offset FFFFFFFC is -4" },
	{ "A3 00 00 00 00", "movl\t%eax, 0", "A3 MOV moffs32,eAX: a zero offset is written" },
	{ "66 A1 78 56 34 12", "movw\t305419896, %ax", "66 A1: a 16-bit datum with the 32-bit address" },
	{ "65 A1 00 00 00 00", "movl\t%gs:0, %eax", "65 is the GS override" },
	{ "65 A3 08 00 00 00", "movl\t%eax, %gs:8", "GS override with A3" },
	{ "CC", "int\t$3", "CC INT3 is INT 3 in one byte" }
};

/*
 * Byte strings outside the subset or malformed; each must be refused.
 *
 * Values referenced: [SDM2] Appendix A (the opcodes outside the subset), Chapter 2.1.1 (the prefixes), and the pages LOCK, SETcc, CMPXCHG8B.
 */
static const struct dec_vector reject_vectors[] = {
	{ "0F 05", NULL, "SYSCALL is not in the 32-bit subset" },
	{ "67 8B 00", NULL, "the address-size prefix 67 selects 16-bit addressing, which is not in the subset" },
	{ "0F 28 C1", NULL, "MOVAPS is SSE" },
	{ "0F 6F C1", NULL, "MOVQ mm is MMX" },
	{ "0F 77", NULL, "EMMS is MMX" },
	{ "9A 00 00 00 00 00 00", NULL, "CALL far ptr16:32" },
	{ "EA 00 00 00 00 00 00", NULL, "JMP far ptr16:32" },
	{ "FF 18", NULL, "FF /3 is CALL m16:32, a far call" },
	{ "FF 28", NULL, "FF /5 is JMP m16:32, a far jump" },
	{ "FF 38", NULL, "FF /7 is not an instruction" },
	{ "FE 10", NULL, "FE /2 is not an instruction" },
	{ "A4", NULL, "MOVSB is a string instruction" },
	{ "A5", NULL, "MOVSD is a string instruction" },
	{ "AA", NULL, "STOSB is a string instruction" },
	{ "F3 A4", NULL, "REP MOVSB" },
	{ "F3 C3", NULL, "a repeat prefix on RET" },
	{ "F2 E8 00 00 00 00", NULL, "a repeat prefix on CALL" },
	{ "8C D8", NULL, "MOV r/m,Sreg moves a segment register" },
	{ "8E D8", NULL, "MOV Sreg,r/m" },
	{ "CE", NULL, "INTO" },
	{ "F0 39 18", NULL, "LOCK on CMP, which does not write its destination" },
	{ "F0 8B 00", NULL, "LOCK on MOV, which cannot be locked" },
	{ "F0 03 18", NULL, "LOCK on ADD with the memory operand as the source" },
	{ "F0 01 C3", NULL, "LOCK with a register destination" },
	{ "F0 90", NULL, "LOCK on NOP" },
	{ "F0 FF D0", NULL, "LOCK on CALL" },
	{ "F0 87 C3", NULL, "LOCK on XCHG with registers only" },
	{ "F0 0F C7 C8", NULL, "LOCK with CMPXCHG8B in register form" },
	{ "F0 D9 00", NULL, "LOCK on an x87 instruction" },
	{ "66 50", NULL, "PUSH with the operand-size prefix is not in the subset" },
	{ "66 58", NULL, "POP with the operand-size prefix" },
	{ "66 E8 00 00 00 00", NULL, "CALL with the operand-size prefix is a 16-bit call" },
	{ "66 C3", NULL, "RET with the operand-size prefix" },
	{ "66 74 00", NULL, "Jcc with the operand-size prefix" },
	{ "66 0F C8", NULL, "BSWAP r16 is undefined" },
	{ "66 0F B7 C3", NULL, "MOVZX r16,r/m16 has no meaning" },
	{ "66 90", NULL, "XCHG AX,AX with the operand-size prefix" },
	{ "66 80 C0 05", NULL, "a byte operation has no operand-size prefix" },
	{ "66 D9 00", NULL, "an x87 instruction with the operand-size prefix" },
	{ "66 99", NULL, "CWD is not in the subset" },
	{ "0F 94 C8", NULL, "SETE with a non-zero reg field" },
	{ "0F C7 C8", NULL, "CMPXCHG8B needs a memory operand" },
	{ "0F C7 00", NULL, "0F C7 /0 is not in the subset" },
	{ "8D C0", NULL, "LEA needs a memory operand" },
	{ "65 8D 00", NULL, "LEA does not address memory, a segment prefix means nothing" },
	{ "65 90", NULL, "a segment prefix with no memory operand" },
	{ "65 89 D8", NULL, "a segment prefix with a register operand" },
	{ "65 D9 C0", NULL, "a segment prefix on an x87 register form" },
	{ "66 66 89 D8", NULL, "the operand-size prefix twice" },
	{ "F0 F0 01 18", NULL, "LOCK twice" },
	{ "65 65 8B 00", NULL, "the GS override twice" },
	{ "26 8B 00", NULL, "the ES override is not in the subset" },
	{ "2E 8B 00", NULL, "the CS override" },
	{ "36 8B 00", NULL, "the SS override" },
	{ "3E 8B 00", NULL, "the DS override" },
	{ "64 8B 00", NULL, "the FS override is not in the subset (GS is)" },
	{ "0F A2", NULL, "CPUID is not in the subset" },
	{ "0F A5 D8", NULL, "SHLD by CL is not in the subset" },
	{ "0F AD D8", NULL, "SHRD by CL is not in the subset" },
	{ "0F A5 D8 05", NULL, "0F A5 is not SHLD with an immediate" },
	{ "0F AD D8 05", NULL, "0F AD is not SHRD with an immediate" },
	{ "0F 0C", NULL, "0F 0C is not UD2 (0F 0B is)" },
	{ "0F 0A", NULL, "0F 0A is not UD2" },
	{ "F8 38", NULL, "F8 is CLC, not a Group 3 instruction with /7" },
	{ "F9 38", NULL, "F9 is STC" },
	{ "D9 E9", NULL, "D9 E9 is FLDL2T, not FLD1 (D9 E8)" },
	{ "D9 EF", NULL, "D9 EF is not FLDZ (D9 EE)" },
	{ "D9 E2", NULL, "D9 E2 is not an instruction" },
	{ "D9 E3", NULL, "D9 E3 is not an instruction" },
	{ "C1 C0 05", NULL, "C1 /0 is ROL, not in the subset" },
	{ "C1 D0 05", NULL, "C1 /2 is RCL" },
	{ "C1 F0 05", NULL, "C1 /6 is not an instruction" },
	{ "D1 C8", NULL, "D1 /1 is ROR" },
	{ "F7 C8 01 00 00 00", NULL, "F7 /1 is not an instruction in the manual" },
	{ "82 C0 01", NULL, "82 is the same as 80 only in 16-bit mode and is not in the subset" },
	{ "06", NULL, "PUSH ES" },
	{ "27", NULL, "DAA" },
	{ "60", NULL, "PUSHA" },
	{ "9C", NULL, "PUSHF is not in the subset" },
	{ "C8 00 00 00", NULL, "ENTER" },
	{ "E4 10", NULL, "IN is a system instruction" },
	{ "E3 00", NULL, "JECXZ is not in the subset" },
	{ "E2 00", NULL, "LOOP is not in the subset" },
	{ "D9 D0", NULL, "FNOP" },
	{ "D9 FA", NULL, "FSQRT is not in the subset" },
	{ "DA C1", NULL, "FCMOVB" },
	{ "DB E9", NULL, "FUCOMI (the pop form is in the subset, this one is not)" },
	{ "DB 28", NULL, "FLD m80fp is not in the subset" },
	{ "D8 10", NULL, "FCOM m32fp is not in the subset" },
	{ "DA 00", NULL, "FIADD m32int is not in the subset" },
	{ "DC 10", NULL, "FCOM m64fp is not in the subset" },
	{ "D9 20", NULL, "FLDENV is not in the subset" },
	{ "DF E1", NULL, "DF E1 is not an instruction" },
	{ "0F 1F 00", NULL, "multi-byte NOP is not in the subset" },
	{ "0F 0D 00", NULL, "PREFETCH" },
	{ "0F 31", NULL, "RDTSC" },
	{ "0F AB 18", NULL, "BTS" },
	{ "0F BC C3", NULL, "BSF" },
	{ "98", NULL, "CWDE is not in the subset" },
	{ "A6", NULL, "CMPSB" },
	{ "F5", NULL, "CMC" },
	{ "FC", NULL, "CLD" },
	{ "F0 83 38 00", NULL, "LOCK on CMP with an immediate (83 /7)" },
	{ "F0 80 38 00", NULL, "LOCK on CMP with an immediate (80 /7)" },
	{ "F0 81 38 00 00 00 00", NULL, "LOCK on CMP with an immediate (81 /7)" },
	{ "66 9E", NULL, "SAHF with the operand-size prefix" },
	{ "66 F4", NULL, "HLT with the operand-size prefix" },
	{ "66 C9", NULL, "LEAVE with the operand-size prefix is a 16-bit leave" },
	{ "66 0F 0B", NULL, "UD2 with the operand-size prefix" },
	{ "66 CD 80", NULL, "INT with the operand-size prefix" },
	{ "66 FF D0", NULL, "CALL r/m with the operand-size prefix is a 16-bit call" },
	{ "66 FF E0", NULL, "JMP r/m with the operand-size prefix" },
	{ "66 FF 30", NULL, "PUSH r/m with the operand-size prefix is not in the subset" },
	{ "66 8F 00", NULL, "POP r/m with the operand-size prefix" },
	{ "66 68 00 00 00 00", NULL, "PUSH imm32 with the operand-size prefix" },
	{ "66 6A 01", NULL, "PUSH imm8 with the operand-size prefix" },
	{ "66 EB 00", NULL, "JMP rel8 with the operand-size prefix" },
	{ "66 E9 00 00", NULL, "JMP rel with the operand-size prefix is a 16-bit jump" },
	{ "66 0F 84 00 00", NULL, "Jcc rel with the operand-size prefix" },
	{ "66 C2 08 00", NULL, "RET imm16 with the operand-size prefix" },
	{ "66 0F C7 0B", NULL, "CMPXCHG8B with the operand-size prefix" },
	{ "66 0F 94 C0", NULL, "SETcc with the operand-size prefix" },
	{ "66 A8 01", NULL, "TEST AL with the operand-size prefix" },
	{ "", NULL, "no bytes at all" },
	{ "F6 E3", NULL, "F6 /4 MUL r/m8 is the byte form of MUL, which the instruction list does not take: the one-operand multiply and divide are the 32-bit forms" },
	{ "F6 EB", NULL, "F6 /5 IMUL r/m8: the byte form is outside the list" },
	{ "F6 F3", NULL, "F6 /6 DIV r/m8: the byte form is outside the list" },
	{ "F6 FB", NULL, "F6 /7 IDIV r/m8: the byte form is outside the list" },
	{ "66 F7 E3", NULL, "66 F7 /4 MUL r/m16: the 16-bit form is outside the list" },
	{ "66 F7 EB", NULL, "66 F7 /5 IMUL r/m16: the 16-bit form is outside the list" },
	{ "66 F7 F3", NULL, "66 F7 /6 DIV r/m16: the 16-bit form is outside the list" },
	{ "66 F7 FB", NULL, "66 F7 /7 IDIV r/m16: the 16-bit form is outside the list" },
	{ "66 8D 45 08", NULL, "66 8D /r LEA r16,m: the 16-bit destination is outside the list" },
	{ "66 0F 44 C3", NULL, "66 0F 44 CMOVE r16,r/m16: the 16-bit conditional move is outside the list" },
	{ "66 0F 4F C3", NULL, "66 0F 4F CMOVG r16,r/m16" },
	{ "65 8D 00", NULL, "LEA with a segment override: the address is not used to reach memory, so the override has no meaning and the form is outside the list" },
	{ "8D C0", NULL, "LEA with a register in ModRM (11:000:000) has no address" }
};

/*
 * One run of opcodes whose low three bits are a register operand, tried for all eight values of the register.
 */
struct register_run {
	const char *prefix;		/* the opcode bytes before the one that carries the register, in hex; "" for none */
	unsigned char first;		/* the opcode byte with the register 0 */
	const char *trailer;		/* the bytes after it, in hex (an immediate) */
	const char *format;		/* the text, with %s for the register name of the run and %s for the second operand where the style asks */
	int style;			/* RS_* */
	const char *mnemonic;		/* the text before the tab */
};

/* The styles of a register run: what the register number names. */
#define RS_R32		0	/* the 32-bit register is the only operand */
#define RS_R8_IMM	1	/* the 8-bit register after an immediate */
#define RS_R32_IMM	2	/* the 32-bit register after an immediate */
#define RS_XCHG		3	/* eax, then the 32-bit register */
#define RS_STI		4	/* %st(i) alone */
#define RS_STI_ST	5	/* %st(i), %st */
#define RS_ST_STI	6	/* %st, %st(i) */

/*
 * The runs of opcodes with a register in the low bits.
 *
 * Values referenced: [SDM2] Appendix A Tables A-2 (40 to 5F, 91 to 97, B0 to BF), A-4 (0F C8 to CF) and A-7 to A-14 (the x87 register rows).
 */
static const struct register_run register_runs[] = {
	{ "", 0x40, "", "incl", RS_R32, "incl" },
	{ "", 0x48, "", "decl", RS_R32, "decl" },
	{ "", 0x50, "", "pushl", RS_R32, "pushl" },
	{ "", 0x58, "", "popl", RS_R32, "popl" },
	{ "0F", 0xC8, "", "bswapl", RS_R32, "bswapl" },
	{ "", 0x91, "", "xchgl", RS_XCHG, "xchgl" },
	{ "", 0xB0, "05", "movb", RS_R8_IMM, "movb" },
	{ "", 0xB8, "78 56 34 12", "movl", RS_R32_IMM, "movl" },
	{ "D8", 0xC0, "", "fadd", RS_STI_ST, "fadd" },
	{ "D8", 0xC8, "", "fmul", RS_STI_ST, "fmul" },
	{ "D8", 0xD0, "", "fcom", RS_STI, "fcom" },
	{ "D8", 0xD8, "", "fcomp", RS_STI, "fcomp" },
	{ "D8", 0xE0, "", "fsub", RS_STI_ST, "fsub" },
	{ "D8", 0xE8, "", "fsubr", RS_STI_ST, "fsubr" },
	{ "D8", 0xF0, "", "fdiv", RS_STI_ST, "fdiv" },
	{ "D8", 0xF8, "", "fdivr", RS_STI_ST, "fdivr" },
	{ "D9", 0xC0, "", "fld", RS_STI, "fld" },
	{ "D9", 0xC8, "", "fxch", RS_STI, "fxch" },
	{ "DC", 0xC0, "", "fadd", RS_ST_STI, "fadd" },
	{ "DC", 0xC8, "", "fmul", RS_ST_STI, "fmul" },
	{ "DC", 0xE0, "", "fsub", RS_ST_STI, "fsub" },
	{ "DC", 0xE8, "", "fsubr", RS_ST_STI, "fsubr" },
	{ "DC", 0xF0, "", "fdiv", RS_ST_STI, "fdiv" },
	{ "DC", 0xF8, "", "fdivr", RS_ST_STI, "fdivr" },
	{ "DD", 0xD0, "", "fst", RS_STI, "fst" },
	{ "DD", 0xD8, "", "fstp", RS_STI, "fstp" },
	{ "DD", 0xE0, "", "fucom", RS_STI, "fucom" },
	{ "DD", 0xE8, "", "fucomp", RS_STI, "fucomp" },
	{ "DE", 0xC0, "", "faddp", RS_ST_STI, "faddp" },
	{ "DE", 0xC8, "", "fmulp", RS_ST_STI, "fmulp" },
	{ "DE", 0xE0, "", "fsubp", RS_ST_STI, "fsubp" },
	{ "DE", 0xE8, "", "fsubrp", RS_ST_STI, "fsubrp" },
	{ "DE", 0xF0, "", "fdivp", RS_ST_STI, "fdivp" },
	{ "DE", 0xF8, "", "fdivrp", RS_ST_STI, "fdivrp" },
	{ "DF", 0xE8, "", "fucomip", RS_STI_ST, "fucomip" },
	{ "DF", 0xF0, "", "fcomip", RS_STI_ST, "fcomip" }
};

/* The names of the registers of the three sizes, by register number, as the text spells them. */
static const char *const names32[8] = { "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi" };
static const char *const names8[8] = { "al", "cl", "dl", "bl", "ah", "ch", "dh", "bh" };

/* How many round-trip instructions the random test builds at least (the number it builds is a multiple of the number of forms, rounded up). */
#define ROUNDTRIP_CASES		200000UL

/* How many random byte strings the byte round trip decodes. */
#define ROUNDTRIP_BYTE_CASES	400000UL

/* The most forms the round-trip table holds. */
#define RT_FORM_MAX		1400

/* How many mismatches of each kind are printed in full; the rest are only counted. */
#define RT_REPORT_LIMIT		40UL

/* The most bytes of one assembled instruction the round trip keeps. */
#define RT_BYTES_SIZE		64

/*
 * The kinds of operand a round-trip form takes, each with the values the generator draws for it.
 */
enum rt_kind {
	RK_NONE,
	RK_R8,			/* an 8-bit register: %al to %bl and %ah to %bh */
	RK_R16,			/* a 16-bit register */
	RK_R32,			/* a 32-bit register */
	RK_M,			/* a memory operand */
	RK_RM8,			/* an 8-bit register or memory */
	RK_RM16,		/* a 16-bit register or memory */
	RK_RM32,		/* a 32-bit register or memory */
	RK_I8,			/* a signed 8-bit immediate */
	RK_I16,			/* a signed 16-bit immediate */
	RK_I32,			/* a signed 32-bit immediate */
	RK_COUNT8,		/* an unsigned 8-bit immediate: a shift count or an interrupt number */
	RK_COUNT16,		/* an unsigned 16-bit immediate: the bytes a return pops */
	RK_CL,			/* %cl */
	RK_AX,			/* %ax */
	RK_ST0,			/* %st */
	RK_STI,			/* %st(i), i from 0 to 7 */
	RK_REL,			/* a branch target from the start of the instruction */
	RK_IND			/* an indirect branch target: * then a 32-bit register or memory */
};

/*
 * One form of instruction the round trip builds: a mnemonic, whether lock is written before it, and the kind of each operand in AT&T order.
 */
struct rt_form {
	char mnemonic[16];
	int lock;
	unsigned kind[3];
};

/*
 * An encoding the encoder does not write that stands for the same instruction as one it does: the bytes, the text they decode to, and the bytes the encoder writes for that text.
 *
 * Values referenced: [SDM2] Appendix A Table A-2 (the one-byte opcode map), Table A-6 (the groups 2 and 3) and the page of each instruction.
 */
struct alt_vector {
	const char *bytes;		/* the encoding the encoder does not write */
	const char *text;		/* what it decodes to */
	const char *encoder_bytes;	/* the encoding the encoder writes for that text */
	const char *derivation;		/* how both follow from the manual */
};

/*
 * Instructions in the encodings the encoder does not write, with the encoder's encodings of the same instructions worked out by hand.
 *
 * The encoder writes the one-byte forms of inc, dec, xchg with the accumulator, the ALU operations, test and the moves with an absolute address when they exist, D0 and D1 for a shift by one, CC for int 3, 83 /n ib when an immediate fits a signed byte, and the 8-bit displacement of a jump to a target it reaches.
 */
static const struct alt_vector alt_vectors[] = {
	/* INC and DEC through ModRM. */
	{ "FF C0", "incl\t%eax", "40", "FF /0 INC r/m32: ModRM 11:000:000 against 40+rd INC r32" },
	{ "FF C7", "incl\t%edi", "47", "FF /0 with rm 111 against 47+rd: edi is register 7" },
	{ "FF C8", "decl\t%eax", "48", "FF /1 DEC r/m32: ModRM 11:001:000 against 48+rd DEC r32" },
	{ "FF CD", "decl\t%ebp", "4D", "FF /1 with rm 101 against 4D: 48 + 5" },
	{ "66 FF C1", "incw\t%cx", "66 41", "66 FF /0 with rm 001 against 66 40+rw: 40 + 1" },
	{ "66 FF CA", "decw\t%dx", "66 4A", "66 FF /1 with rm 010 against 66 48+rw: 48 + 2" },

	/* The ALU operations on the accumulator through ModRM or with a wide immediate. */
	{ "80 C0 05", "addb\t$5, %al", "04 05", "80 /0 ib: ModRM 11:000:000 against 04 ib ADD AL,imm8" },
	{ "05 05 00 00 00", "addl\t$5, %eax", "83 C0 05", "05 id against 83 /0 ib: 5 fits a signed byte" },
	{ "81 C0 00 01 00 00", "addl\t$256, %eax", "05 00 01 00 00", "81 /0 id against 05 id ADD EAX,imm32: 256 does not fit a signed byte" },
	{ "80 C8 01", "orb\t$1, %al", "0C 01", "80 /1 ib: ModRM 11:001:000 against 0C ib OR AL,imm8" },
	{ "81 C8 78 56 34 12", "orl\t$305419896, %eax", "0D 78 56 34 12", "81 /1 id against 0D id" },
	{ "80 D0 7F", "adcb\t$127, %al", "14 7F", "80 /2 ib against 14 ib ADC AL,imm8" },
	{ "15 FF FF FF FF", "adcl\t$-1, %eax", "83 D0 FF", "15 id against 83 /2 ib: -1 fits a signed byte" },
	{ "80 D8 01", "sbbb\t$1, %al", "1C 01", "80 /3 ib against 1C ib SBB AL,imm8" },
	{ "81 D8 00 10 00 00", "sbbl\t$4096, %eax", "1D 00 10 00 00", "81 /3 id against 1D id" },
	{ "80 E0 0F", "andb\t$15, %al", "24 0F", "80 /4 ib against 24 ib AND AL,imm8" },
	{ "81 E0 FF 00 00 00", "andl\t$255, %eax", "25 FF 00 00 00", "81 /4 id against 25 id: 255 does not fit a signed byte" },
	{ "80 E8 80", "subb\t$-128, %al", "2C 80", "80 /5 ib against 2C ib SUB AL,imm8" },
	{ "2D 80 FF FF FF", "subl\t$-128, %eax", "83 E8 80", "2D id against 83 /5 ib: -128 fits a signed byte" },
	{ "80 F0 AA", "xorb\t$-86, %al", "34 AA", "80 /6 ib against 34 ib XOR AL,imm8" },
	{ "81 F0 00 00 00 80", "xorl\t$-2147483648, %eax", "35 00 00 00 80", "81 /6 id against 35 id" },
	{ "80 F8 00", "cmpb\t$0, %al", "3C 00", "80 /7 ib against 3C ib CMP AL,imm8" },
	{ "81 F8 FF 00 00 00", "cmpl\t$255, %eax", "3D FF 00 00 00", "81 /7 id against 3D id" },
	{ "66 81 C0 34 12", "addw\t$4660, %ax", "66 05 34 12", "66 81 /0 iw against 66 05 iw ADD AX,imm16" },
	{ "66 05 05 00", "addw\t$5, %ax", "66 83 C0 05", "66 05 iw against 66 83 /0 ib: 5 fits a signed byte" },

	/* TEST with the accumulator through ModRM. */
	{ "F6 C0 01", "testb\t$1, %al", "A8 01", "F6 /0 ib: ModRM 11:000:000 against A8 ib TEST AL,imm8" },
	{ "F7 C0 00 01 00 00", "testl\t$256, %eax", "A9 00 01 00 00", "F7 /0 id against A9 id" },
	{ "66 F7 C0 34 12", "testw\t$4660, %ax", "66 A9 34 12", "66 F7 /0 iw against 66 A9 iw" },

	/* Shifts by one through the count. */
	{ "C1 E0 01", "shll\t$1, %eax", "D1 E0", "C1 /4 ib with ib = 1 against D1 /4 SHL r/m32,1" },
	{ "C1 E8 01", "shrl\t$1, %eax", "D1 E8", "C1 /5 ib against D1 /5 SHR r/m32,1" },
	{ "C1 F8 01", "sarl\t$1, %eax", "D1 F8", "C1 /7 ib against D1 /7 SAR r/m32,1" },
	{ "C0 E0 01", "shlb\t$1, %al", "D0 E0", "C0 /4 ib against D0 /4 SHL r/m8,1" },
	{ "C0 F8 01", "sarb\t$1, %al", "D0 F8", "C0 /7 ib against D0 /7 SAR r/m8,1" },
	{ "C1 65 FC 01", "shll\t$1, -4(%ebp)", "D1 65 FC", "C1 /4 with ModRM 01:100:101 and disp8 FC against D1 /4" },
	{ "66 C1 E0 01", "shlw\t$1, %ax", "66 D1 E0", "66 C1 /4 ib against 66 D1 /4" },

	/* Branches with a 32-bit displacement to a target within reach of the 8-bit form: the text gives the target from the start, and the encoder writes the short form (the assembler picks it when the target is a distance it reaches). */
	{ "0F 80 0C 00 00 00", "jo\t.+18", "70 10", "0F 80+cc cd against 70+cc cb: 6 + 12 = 18 = 2 + 16" },
	{ "0F 84 01 00 00 00", "je\t.+7", "74 05", "0F 84 JE: target 6 + 1 = 7 = 2 + 5" },
	{ "0F 85 FA FF FF FF", "jne\t.+0", "75 FE", "0F 85 jumps to itself: displacement -6 in the 6-byte form, -2 in the 2-byte form" },
	{ "0F 8F EC FF FF FF", "jg\t.-14", "7F F0", "0F 8F: target 6 - 20 = -14 = 2 - 16" },
	{ "E9 FD FF FF FF", "jmp\t.+2", "EB 00", "E9 cd JMP rel32 against EB cb: 5 - 3 = 2 = 2 + 0" },
	{ "E9 FB FF FF FF", "jmp\t.+0", "EB FE", "E9 jumps to itself: -5 in the 5-byte form, -2 in the 2-byte form" },

	/* Exchange with the accumulator, the accumulator moves to and from an absolute address, and the interrupt. */
	{ "87 C8", "xchgl\t%ecx, %eax", "91", "87 /r XCHG r/m32,r32: ModRM 11:001:000 against 90+rd XCHG EAX,r32: ecx is register 1" },
	{ "87 F8", "xchgl\t%edi, %eax", "97", "87 /r: ModRM 11:111:000 against 90+rd with edi, register 7" },
	{ "66 87 D8", "xchgw\t%bx, %ax", "66 93", "66 87 /r: ModRM 11:011:000 against 66 90+rw with bx, register 3" },
	{ "8A 05 78 56 34 12", "movb\t305419896, %al", "A0 78 56 34 12", "8A /r: ModRM 00:000:101 with a disp32 against A0 MOV AL,moffs8" },
	{ "8B 05 78 56 34 12", "movl\t305419896, %eax", "A1 78 56 34 12", "8B /r with ModRM 00:000:101 against A1 MOV eAX,moffs32" },
	{ "88 05 FC FF FF FF", "movb\t%al, -4", "A2 FC FF FF FF", "88 /r with ModRM 00:000:101 against A2 MOV moffs8,AL" },
	{ "89 05 00 00 00 00", "movl\t%eax, 0", "A3 00 00 00 00", "89 /r with ModRM 00:000:101 against A3 MOV moffs32,eAX" },
	{ "CD 03", "int\t$3", "CC", "CD ib INT imm8 with ib = 3 against CC INT3" }
};

/*
 * Branches whose target is far enough to wrap past an end of the 32-bit address space: the encoding is written back unchanged, and the text is the target as a signed 32-bit number.
 *
 * Values referenced: [SDM2] JMP, CALL and Jcc (the displacement is added to the address of the next instruction modulo 2^32).
 */
static const struct alt_vector wrap_vectors[] = {
	{ "E9 FB FF FF 7F", "jmp\t.-2147483648", "E9 FB FF FF 7F", "5 + 7FFFFFFB = 80000000: the lowest signed 32-bit target" },
	{ "E9 FF FF FF 7F", "jmp\t.-2147483644", "E9 FF FF FF 7F", "5 + 7FFFFFFF = 80000004: wraps to -2147483644" },
	{ "E8 00 00 00 80", "call\t.-2147483643", "E8 00 00 00 80", "5 + 80000000 = 80000005: wraps to -2147483643" },
	{ "E8 FA FF FF 7F", "call\t.+2147483647", "E8 FA FF FF 7F", "5 + 7FFFFFFA = 7FFFFFFF: the highest signed 32-bit target" },
	{ "0F 85 FF FF FF 7F", "jne\t.-2147483643", "0F 85 FF FF FF 7F", "6 + 7FFFFFFF = 80000005: wraps to -2147483643" },
	{ "0F 85 00 00 00 80", "jne\t.-2147483642", "0F 85 00 00 00 80", "6 + 80000000 = 80000006: wraps to -2147483642" },
	{ "E9 00 00 00 00", "jmp\t.+5", "EB 03", "the next instruction: the short form reaches it, 2 + 3" },
	{ "E9 FB FF FF FF", "jmp\t.+0", "EB FE", "the instruction itself: the short form reaches it, 2 - 2" }
};

/* The state of the generator that drives the round trips: a fixed seed, so a failure repeats. */
static uint32_t rt_state;

/* How many instructions were built, how many came back as another text or other bytes, and how many the encoder refused. */
static unsigned long rt_cases;
static unsigned long rt_mismatches;
static unsigned long rt_refused;

/* The forms of the round trip: built once, from the instruction list of the manual and of the design of the encoder. */
static struct rt_form rt_forms[RT_FORM_MAX];
static unsigned rt_form_count;

/* The assembler core's target and operation table for the round trip: the i386 target and a copy of the table the assembler finds for it. */
static const struct zc_target *rt_target;
static struct as_target_ops rt_ops;

/* Where the assembler's messages go: a scratch file nobody reads. */
static FILE *rt_diagnostic_stream;

/* The condition codes in the order of their four-bit value, with the first spelling of each. */
static const char *const rt_conditions[16] = {
	"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"
};

/* Forward declarations of the static functions. */
static unsigned hex_bytes(const char *text, unsigned char *out);
static int decode_exact(const unsigned char *bytes, size_t length, char *text, size_t text_size, unsigned *inst_length);
static void check_vectors(const struct dec_vector *vectors, size_t count, const char *group);
static void test_dec_table(void);
static void test_dec_register_runs(void);
static void test_dec_short_forms(void);
static void test_dec_truncated(void);
static void test_dec_text_size(void);
static void test_dec_random_bytes(void);
static void test_dec_reject(void);
static void test_roundtrip_random(void);
static void test_roundtrip_bytes(void);
static void make_roundtrip_ops(void);
static int assemble_one(const char *text, unsigned char *bytes, size_t capacity, unsigned *length);
static uint32_t rt_next(void);
static uint32_t rt_below(uint32_t limit);
static struct i386_asm_operand rt_operand_none(void);
static struct i386_asm_operand rt_register(unsigned number, unsigned size);
static struct i386_asm_operand rt_immediate(int64_t value);
static int64_t rt_random_value(unsigned bits);
static struct i386_asm_operand rt_memory(void);
static struct i386_asm_operand rt_operand(unsigned kind);
static void add_form(const char *mnemonic, int lock, unsigned kind0, unsigned kind1, unsigned kind2);
static void build_forms(void);
static void report_roundtrip(const char *what, const char *text, const unsigned char *bytes, unsigned length, const char *other);
static void swap_exchange_operands(const char *text, char *out, size_t size);
static void run_roundtrip_case(const struct rt_form *form);
static void check_alt_vectors(const struct alt_vector *vectors, size_t count, const char *group);
static int prefixes_reordered(const unsigned char *bytes, unsigned length, const unsigned char *other, unsigned other_length);
static const char *explain_difference(const unsigned char *bytes, unsigned length, const unsigned char *written, unsigned written_length);
static int written_short_branch(const unsigned char *bytes, unsigned length, unsigned position, unsigned two_byte, unsigned opcode, const unsigned char *written, unsigned written_length);
static void run_random_roundtrip_bytes(void);

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_dec_table();
	test_dec_register_runs();
	test_dec_short_forms();
	test_dec_truncated();
	test_dec_text_size();
	test_dec_reject();
	test_dec_random_bytes();
	test_roundtrip_random();
	test_roundtrip_bytes();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_i386_dec");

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
	char *text,
	size_t text_size,
	unsigned *inst_length)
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
	status = i386dec_decode(copy, length, text, text_size, inst_length);
	free(copy);

	/* Reports the decoder's answer. */
	return status;
}

/*
 * Decodes every vector of a table and compares the text and the length with the bytes; a vector with no text must be refused.
 */
static void
check_vectors(
	const struct dec_vector *vectors,
	size_t count,
	const char *group)
{
	size_t index;
	unsigned char bytes[INSTRUCTION_SIZE];
	unsigned byte_count;
	char text[TEXT_SIZE];
	unsigned inst_length;
	int status;

	/* Decodes each vector. */
	for (index = 0;
	     index < count;
	     index++) {
		byte_count = hex_bytes(vectors[index].bytes, bytes);
		inst_length = 0;
		text[0] = '\0';
		status = decode_exact(bytes, byte_count, text, sizeof(text), &inst_length);

		/* A vector with no text must be refused. */
		if (vectors[index].text == NULL) {
			if (status != -1)
				fprintf(stderr, "%s: [%s] decodes to \"%s\", expected a refusal (%s)\n", group, vectors[index].bytes, text, vectors[index].derivation);
			CHECK_I64(status, -1);
			continue;
		}

		/* A vector with text decodes to exactly that text, using all its bytes. */
		if (status != 0)
			fprintf(stderr, "%s: [%s] is refused, expected \"%s\" (%s)\n", group, vectors[index].bytes, vectors[index].text, vectors[index].derivation);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;
		if (strcmp(text, vectors[index].text) != 0)
			fprintf(stderr, "%s: [%s] decodes to \"%s\", expected \"%s\" (%s)\n", group, vectors[index].bytes, text, vectors[index].text, vectors[index].derivation);
		CHECK_STR(text, vectors[index].text);
		CHECK_U64(inst_length, byte_count);
	}
}

/*
 * Checks the worked vectors of the whole instruction set of the subset.
 */
static void
test_dec_table(void)
{
	size_t count;

	/* The table is large enough to cover the instruction set. */
	count = sizeof(table_vectors) / sizeof(table_vectors[0]);
	CHECK(count >= TABLE_MINIMUM);

	/* Decodes every vector. */
	check_vectors(table_vectors, count, "table");
}

/*
 * Checks every opcode of the runs that carry a register in their low three bits, for all the registers of each run.
 */
static void
test_dec_register_runs(void)
{
	size_t count;
	size_t index;
	unsigned number;
	char hex[64];
	char expected[TEXT_SIZE];
	char name[16];
	unsigned char bytes[INSTRUCTION_SIZE];
	unsigned byte_count;
	char text[TEXT_SIZE];
	unsigned inst_length;
	int status;
	const struct register_run *run;

	/* Walks each run and each register of it. */
	count = sizeof(register_runs) / sizeof(register_runs[0]);
	for (index = 0;
	     index < count;
	     index++) {
		run = &register_runs[index];
		for (number = 0;
		     number < 8;
		     number++) {
			/* The bytes: the prefix opcode bytes, the opcode with the register, the trailer. */
			sprintf(hex, "%s %02X %s", run->prefix, (unsigned)run->first + number, run->trailer);
			byte_count = hex_bytes(hex, bytes);

			/* The xchg run starts at 91, which is register 1, so it has seven members. */
			if (run->style == RS_XCHG && number == 7)
				continue;

			/* The text the style gives. */
			if (number == 0) {
				strcpy(name, "%st");
			} else {
				sprintf(name, "%%st(%u)", number);
			}
			if (run->style == RS_R32)
				sprintf(expected, "%s\t%%%s", run->mnemonic, names32[number]);
			if (run->style == RS_R8_IMM)
				sprintf(expected, "%s\t$5, %%%s", run->mnemonic, names8[number]);
			if (run->style == RS_R32_IMM)
				sprintf(expected, "%s\t$305419896, %%%s", run->mnemonic, names32[number]);
			if (run->style == RS_XCHG)
				sprintf(expected, "%s\t%%%s, %%eax", run->mnemonic, names32[number + 1]);
			if (run->style == RS_STI)
				sprintf(expected, "%s\t%s", run->mnemonic, name);
			if (run->style == RS_STI_ST)
				sprintf(expected, "%s\t%s, %%st", run->mnemonic, name);
			if (run->style == RS_ST_STI)
				sprintf(expected, "%s\t%%st, %s", run->mnemonic, name);

			/* Decodes and compares. */
			inst_length = 0;
			status = decode_exact(bytes, byte_count, text, sizeof(text), &inst_length);
			if (status != 0 || strcmp(text, expected) != 0)
				fprintf(stderr, "run: [%s] decodes to \"%s\", expected \"%s\"\n", hex, text, expected);
			CHECK_I64(status, 0);
			CHECK_STR(text, expected);
			CHECK_U64(inst_length, byte_count);
		}
	}
}

/*
 * Checks the short forms a compiler does not write.
 */
static void
test_dec_short_forms(void)
{
	size_t count;

	/* The table is large enough to cover the short forms. */
	count = sizeof(short_vectors) / sizeof(short_vectors[0]);
	CHECK(count >= SHORT_MINIMUM);

	/* Decodes every vector. */
	check_vectors(short_vectors, count, "short");
}

/*
 * Checks that every proper prefix of every worked vector is refused, without a read past the end of the bytes (the copy is exactly as long as the prefix).
 */
static void
test_dec_truncated(void)
{
	const struct dec_vector *tables[2];
	size_t counts[2];
	size_t table_index;
	size_t index;
	unsigned char bytes[INSTRUCTION_SIZE];
	unsigned byte_count;
	unsigned cut;
	char text[TEXT_SIZE];
	unsigned inst_length;
	int status;

	/* Walks both tables of worked vectors. */
	tables[0] = table_vectors;
	counts[0] = sizeof(table_vectors) / sizeof(table_vectors[0]);
	tables[1] = short_vectors;
	counts[1] = sizeof(short_vectors) / sizeof(short_vectors[0]);
	for (table_index = 0;
	     table_index < 2;
	     table_index++) {
		for (index = 0;
		     index < counts[table_index];
		     index++) {
			byte_count = hex_bytes(tables[table_index][index].bytes, bytes);

			/* Cuts the vector to one byte, two bytes, up to one byte short. */
			for (cut = 1;
			     cut < byte_count;
			     cut++) {
				status = decode_exact(bytes, cut, text, sizeof(text), &inst_length);
				if (status != -1)
					fprintf(stderr, "truncated: [%s] cut to %u bytes decodes to \"%s\"\n", tables[table_index][index].bytes, cut, text);
				CHECK_I64(status, -1);
			}
		}
	}

	/* No bytes at all are refused. */
	status = decode_exact(bytes, 0, text, sizeof(text), &inst_length);
	CHECK_I64(status, -1);
}

/*
 * Checks the limit on the size of the text: a buffer one byte short of the text with its end is refused, one that holds it is not.
 */
static void
test_dec_text_size(void)
{
	static const unsigned char instruction[] = { 0x8B, 0x84, 0x88, 0x00, 0x01, 0x00, 0x00 };
	const char *expected;
	char *exact;
	char text[TEXT_SIZE];
	size_t size;
	unsigned inst_length;
	int status;

	/* The text of the instruction, whose length decides the sizes tried. */
	expected = "movl\t256(%eax,%ecx,4), %eax";

	/* Every buffer shorter than the text with its end is refused, with no length published. */
	for (size = 0;
	     size <= strlen(expected);
	     size++) {
		inst_length = 99;
		status = decode_exact(instruction, sizeof(instruction), text, size, &inst_length);
		CHECK_I64(status, -1);
		CHECK_U64(inst_length, 99);
	}

	/* A buffer that holds the text and its end gets it; the buffer is exactly that long, so a write past it is a fault the sanitizer reports. */
	exact = (char *)malloc(strlen(expected) + 1);
	if (exact == NULL) {
		fprintf(stderr, "out of memory\n");
		exit(2);
	}
	inst_length = 0;
	status = decode_exact(instruction, sizeof(instruction), exact, strlen(expected) + 1, &inst_length);
	CHECK_I64(status, 0);
	CHECK_STR(exact, expected);
	CHECK_U64(inst_length, sizeof(instruction));
	free(exact);
}

/*
 * Checks the refusals of encodings outside the subset and of malformed ones.
 */
static void
test_dec_reject(void)
{
	size_t count;

	/* The table is large enough to cover the kinds of refusal. */
	count = sizeof(reject_vectors) / sizeof(reject_vectors[0]);
	CHECK(count >= REJECT_MINIMUM);

	/* Decodes every vector, each of which must be refused. */
	check_vectors(reject_vectors, count, "reject");
}

/*
 * Decodes a million byte strings of fifteen bytes from a fixed-seed generator: whatever the answer, the text ends, the length is 1 to 15, and the decode of exactly that many bytes gives the same text while one byte less is refused.
 */
static void
test_dec_random_bytes(void)
{
	unsigned long state;
	unsigned long case_index;
	unsigned char bytes[INSTRUCTION_SIZE];
	unsigned index;
	char text[TEXT_SIZE];
	char again[TEXT_SIZE];
	unsigned inst_length;
	unsigned again_length;
	unsigned long accepted;
	int status;
	int status_again;
	size_t text_length;

	/* Seeds the generator. */
	state = 12345UL;
	accepted = 0;

	/* Decodes each random string. */
	for (case_index = 0;
	     case_index < RANDOM_CASES;
	     case_index++) {
		/* A linear congruential step per byte; the high bits are used. */
		for (index = 0;
		     index < 15;
		     index++) {
			state = (state * 1103515245UL + 12345UL) & 0xFFFFFFFFUL;
			bytes[index] = (unsigned char)((state >> 16) & 0xFFUL);
		}

		/* Every fourth string starts with an opcode of the subset's escapes, so the longer encodings are reached. */
		if (case_index % 4 == 1)
			bytes[0] = 0x0F;
		if (case_index % 4 == 2)
			bytes[0] = (unsigned char)(0xD8 + (bytes[0] & 7));

		/* Decodes 15 bytes. */
		inst_length = 0;
		status = decode_exact(bytes, 15, text, sizeof(text), &inst_length);
		if (status != 0)
			continue;
		accepted++;

		/* The length is one to fifteen bytes and the text ends within the buffer. */
		CHECK(inst_length >= 1);
		CHECK(inst_length <= 15);
		text_length = strlen(text);
		CHECK(text_length > 0);
		CHECK(text_length < sizeof(text));

		/* The decode of exactly the bytes of the instruction gives the same text and length. */
		again_length = 0;
		status_again = decode_exact(bytes, inst_length, again, sizeof(again), &again_length);
		CHECK_I64(status_again, 0);
		CHECK_U64(again_length, inst_length);
		CHECK_STR(again, text);

		/* One byte less runs past the end and is refused. */
		status_again = decode_exact(bytes, inst_length - 1, again, sizeof(again), &again_length);
		CHECK_I64(status_again, -1);
	}

	/* A generator that reaches the instruction set decodes a good share of its strings. */
	printf("test_dec_random_bytes: %lu of %lu strings decoded\n", accepted, RANDOM_CASES);
	CHECK(accepted > RANDOM_CASES / 20);
}

/*
 * Fills the target and the operation table the assembler core is given in the round trips.
 */
static void
make_roundtrip_ops(void)
{
	const struct as_target_ops *ops;

	/* The table is the one the assembler core picks for the i386 CPU. */
	ops = as_target_ops_for(ZC_ARCH_I386);
	CHECK(ops == &i386_as_target_ops);
	rt_ops = *ops;
	rt_target = rt_ops.target;
	CHECK(rt_target == &zc_target_i386);

	/* The messages of refused texts go to a scratch file. */
	rt_diagnostic_stream = tmpfile();
	if (rt_diagnostic_stream == NULL) {
		fprintf(stderr, "cannot open a scratch file\n");
		exit(2);
	}
}

/*
 * Assembles one statement and returns its bytes: 0, or -1 when the assembler refused it, left a relocation, or gave more bytes than capacity.
 */
static int
assemble_one(
	const char *text,
	unsigned char *bytes,
	size_t capacity,
	unsigned *length)
{
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	uint32_t index;
	int status;

	/* Starts a fresh diagnostic sink and an empty object for the text. */
	zc_diag_init(&diag, "test_i386_dec", rt_diagnostic_stream);
	zc_obj_init(&obj, rt_target);

	/* Assembles the text. */
	status = as_assemble_ops("test.s", text, strlen(text), rt_target, &rt_ops, &obj, &diag);
	if (status != 0 || diag.error_count != 0) {
		zc_obj_free(&obj);
		return -1;
	}

	/* The instruction is in .text and leaves nothing to relocate. */
	index = zc_obj_find_section(&obj, ".text");
	section = zc_obj_section_at(&obj, index);
	if (section->relocs.count != 0 || section->data.length > capacity) {
		zc_obj_free(&obj);
		return -1;
	}

	/* Copies the bytes out before the object goes. */
	memcpy(bytes, section->data.data, section->data.length);
	*length = (unsigned)section->data.length;
	zc_obj_free(&obj);

	/* Succeeded: the bytes are the encoding. */
	return 0;
}

/*
 * Returns the next number of the generator (a xorshift step; the state is never zero).
 */
static uint32_t
rt_next(void)
{
	uint32_t value;

	/* One xorshift step. */
	value = rt_state;
	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	rt_state = value;

	/* The new state is the number. */
	return value;
}

/*
 * Returns a number from 0 to limit - 1.
 */
static uint32_t
rt_below(
	uint32_t limit)
{
	/* The high bits are the better ones. */
	return (rt_next() >> 8) % limit;
}

/*
 * Returns an operand that is nothing.
 */
static struct i386_asm_operand
rt_operand_none(void)
{
	struct i386_asm_operand operand;

	/* All fields zero. */
	memset(&operand, 0, sizeof(operand));

	/* The empty operand. */
	return operand;
}

/*
 * Returns a register operand: number is the hardware register number, 0 to 7, which for a one-byte register 4 to 7 names %ah %ch %dh %bh.
 */
static struct i386_asm_operand
rt_register(
	unsigned number,
	unsigned size)
{
	struct i386_asm_operand operand;

	/* A register of the size. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = I386_OPD_REG;
	operand.size = size;

	/* A 16-bit or 32-bit register is named by its hardware number. */
	if (size != 1) {
		operand.reg = (cg_reg)(I386_EAX + number);
		return operand;
	}

	/* A byte register: the numbers 0 to 3 are the low halves, and 4 to 7 the high halves of the registers 0 to 3. */
	operand.reg = (cg_reg)(I386_EAX + (number & 3U));
	if (number >= 4)
		operand.high_byte = 1;

	/* The register operand. */
	return operand;
}

/*
 * Returns an immediate operand with a constant value.
 */
static struct i386_asm_operand
rt_immediate(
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
 * Returns a signed number of the given width in bits, 8, 16 or 32, drawn so that the edges of each encoding (a signed byte, a signed word, the whole width) are common.
 */
static int64_t
rt_random_value(
	unsigned bits)
{
	static const int64_t edges[] = { 0, 1, -1, 2, -2, 127, 128, -128, -129, 255, 256, 32767, 32768, -32768, -32769, 65535, 65536 };
	int64_t high;
	int64_t low;
	int64_t value;
	uint64_t wide;
	uint32_t draw;

	/* The range the width allows. */
	high = ((int64_t)1 << (bits - 1)) - 1;
	low = -high - 1;

	/* One draw in four is a value at an edge, one in four is within a signed byte, and the rest are anywhere in the range. */
	draw = rt_below(8);
	if (draw < 2)
		value = edges[rt_below(ZC_COUNTOF(edges))];
	else if (draw < 4)
		value = (int64_t)rt_below(256) - 128;
	else if (draw == 4)
		value = (rt_below(2) == 0) ? high : low;
	else {
		wide = (uint64_t)rt_next() << 32;
		wide |= (uint64_t)rt_next();
		value = low + (int64_t)(wide % (uint64_t)(high - low + 1));
	}

	/* An edge outside the width is clipped to the range. */
	if (value > high)
		value = high;
	if (value < low)
		value = low;

	/* The value. */
	return value;
}

/*
 * Returns a memory operand of any of the shapes of an address: a base, a base and a displacement, a base and an index, all three, an index and a displacement, and a bare displacement.
 */
static struct i386_asm_operand
rt_memory(void)
{
	struct i386_asm_operand operand;
	static const int64_t byte_edges[4] = { 127, 128, -128, -129 };
	uint32_t shape;
	uint32_t draw;
	unsigned index;
	int64_t displacement;

	/* Chooses the displacement: zero, within a signed byte, at an edge of one, or any 32-bit value. */
	draw = rt_below(10);
	if (draw < 2)
		displacement = 0;
	else if (draw < 5)
		displacement = (int64_t)rt_below(256) - 128;
	else if (draw == 5)
		displacement = byte_edges[rt_below(4)];
	else
		displacement = rt_random_value(32);

	/* Builds the operand: a constant displacement, no registers yet. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = I386_OPD_MEM;
	operand.base = CG_REG_NONE;
	operand.index = CG_REG_NONE;
	operand.scale = 1;
	operand.expr.is_constant = 1;
	operand.expr.value = displacement;

	/* Chooses the shape: 0 a base, 1 a base and a displacement, 2 a base and an index, 3 and 7 all three, 4 an index and a displacement, 5 a bare displacement, 6 a base and a displacement. */
	shape = rt_below(8);

	/* The shapes with a base: any of the eight registers, including %esp (which needs a SIB byte) and %ebp (which has no displacement-free form). */
	if (shape != 4 && shape != 5)
		operand.base = (cg_reg)(I386_EAX + rt_below(8));

	/* The shapes with an index: any register but %esp, and any scale. */
	if (shape == 2 || shape == 3 || shape == 4 || shape == 7) {
		index = rt_below(7);
		if (index >= 4)
			index++;
		operand.index = (cg_reg)(I386_EAX + index);
		operand.scale = 1U << rt_below(4);
	}

	/* The shapes with no displacement of their own. */
	if (shape == 0 || shape == 2)
		operand.expr.value = 0;

	/* The memory operand. */
	return operand;
}

/*
 * Returns an operand of a kind of the forms.
 */
static struct i386_asm_operand
rt_operand(
	unsigned kind)
{
	struct i386_asm_operand operand;
	int64_t value;
	uint32_t draw;

	/* Draws by kind. */
	switch (kind) {
	case RK_R8:
		return rt_register(rt_below(8), 1);
	case RK_R16:
		return rt_register(rt_below(8), 2);
	case RK_R32:
		return rt_register(rt_below(8), 4);
	case RK_M:
		return rt_memory();
	case RK_RM8:
		if (rt_below(2) == 0)
			return rt_register(rt_below(8), 1);
		return rt_memory();
	case RK_RM16:
		if (rt_below(2) == 0)
			return rt_register(rt_below(8), 2);
		return rt_memory();
	case RK_RM32:
		if (rt_below(2) == 0)
			return rt_register(rt_below(8), 4);
		return rt_memory();
	case RK_I8:
		return rt_immediate(rt_random_value(8));
	case RK_I16:
		return rt_immediate(rt_random_value(16));
	case RK_I32:
		return rt_immediate(rt_random_value(32));
	case RK_COUNT8:
		return rt_immediate((int64_t)rt_below(256));
	case RK_COUNT16:
		return rt_immediate((int64_t)rt_below(65536));
	case RK_CL:
		return rt_register(1, 1);
	case RK_AX:
		return rt_register(0, 2);
	case RK_ST0:
		memset(&operand, 0, sizeof(operand));
		operand.kind = I386_OPD_ST;
		return operand;
	case RK_STI:
		memset(&operand, 0, sizeof(operand));
		operand.kind = I386_OPD_ST;
		operand.st_index = rt_below(8);
		return operand;
	case RK_REL:
		/* A target near the instruction, within a few pages, or anywhere in the 32-bit address space (the ends wrap around). */
		draw = rt_below(10);
		if (draw < 4)
			value = (int64_t)rt_below(500) - 200;
		else if (draw < 7)
			value = (int64_t)rt_below(140000) - 70000;
		else
			value = rt_random_value(32);
		memset(&operand, 0, sizeof(operand));
		operand.kind = I386_OPD_TARGET;
		operand.scale = 1;
		operand.expr.is_constant = 1;
		operand.expr.value = value;
		return operand;
	case RK_IND:
		if (rt_below(2) == 0)
			operand = rt_register(rt_below(8), 4);
		else
			operand = rt_memory();
		operand.indirect = 1;
		return operand;
	default:
		break;
	}

	/* No operand. */
	return rt_operand_none();
}

/*
 * Adds one form to the table of the round trip.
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

	/* The table is a fixed size. */
	if (rt_form_count >= RT_FORM_MAX) {
		fprintf(stderr, "too many round-trip forms\n");
		exit(2);
	}
	form = &rt_forms[rt_form_count];
	rt_form_count++;

	/* The mnemonic, the prefix and the kinds. */
	strcpy(form->mnemonic, mnemonic);
	form->lock = lock;
	form->kind[0] = kind0;
	form->kind[1] = kind1;
	form->kind[2] = kind2;
}

/*
 * Builds the forms of the round trip from the list of instructions of the encoder's documentation: the integer instructions in the three sizes, the conditional ones in the sixteen conditions, the atomic ones with and without lock, and the x87 instructions with their registers and memory sizes.
 */
static void
build_forms(void)
{
	static const char suffixes[3] = { 'b', 'w', 'l' };
	static const unsigned reg_kind[3] = { RK_R8, RK_R16, RK_R32 };
	static const unsigned rm_kind[3] = { RK_RM8, RK_RM16, RK_RM32 };
	static const unsigned imm_kind[3] = { RK_I8, RK_I16, RK_I32 };
	static const char *const alu_names[8] = { "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp" };
	static const char *const unary_names[8] = { "inc", "dec", "neg", "not", "mul", "imul", "div", "idiv" };
	static const char *const shift_names[3] = { "shl", "shr", "sar" };
	static const char *const extend_names[6] = { "movzbl", "movsbl", "movzwl", "movswl", "movzbw", "movsbw" };
	static const unsigned extend_source[6] = { RK_RM8, RK_RM8, RK_RM16, RK_RM16, RK_RM8, RK_RM8 };
	static const unsigned extend_destination[6] = { RK_R32, RK_R32, RK_R32, RK_R32, RK_R16, RK_R16 };
	static const char *const atomic_names[3] = { "xchg", "xadd", "cmpxchg" };
	static const char *const none_names[] = {
		"ret", "leave", "nop", "hlt", "ud2", "cltd", "sahf", "fchs", "fabs", "fldz", "fld1", "fucompp", "fcompp"
	};
	static const char *const x87_memory[] = {
		"flds", "fldl", "fsts", "fstl", "fstps", "fstpl", "filds", "fildl", "fildll", "fistps", "fistpl", "fistpll",
		"fnstcw", "fldcw", "fnstsw"
	};
	static const char *const x87_arith[] = { "fadd", "fsub", "fsubr", "fmul", "fdiv", "fdivr" };
	static const char *const x87_register[] = { "fld", "fst", "fstp", "fxch", "fucom", "fucomp", "fcom", "fcomp" };
	char name[24];
	unsigned alu;
	unsigned size;
	unsigned index;
	unsigned condition;

	/* The ALU operations in the three sizes: a register to a register or memory, memory to a register, an immediate to a register or memory; and the forms that take lock, a memory destination of every operation but cmp. */
	rt_form_count = 0;
	for (alu = 0;
	     alu < 8;
	     alu++) {
		for (size = 0;
		     size < 3;
		     size++) {
			sprintf(name, "%s%c", alu_names[alu], suffixes[size]);
			add_form(name, 0, reg_kind[size], rm_kind[size], RK_NONE);
			add_form(name, 0, RK_M, reg_kind[size], RK_NONE);
			add_form(name, 0, imm_kind[size], rm_kind[size], RK_NONE);
			if (alu != 7) {
				add_form(name, 1, reg_kind[size], RK_M, RK_NONE);
				add_form(name, 1, imm_kind[size], RK_M, RK_NONE);
			}
		}
	}

	/* Test and mov in the three sizes. */
	for (size = 0;
	     size < 3;
	     size++) {
		sprintf(name, "test%c", suffixes[size]);
		add_form(name, 0, reg_kind[size], rm_kind[size], RK_NONE);
		add_form(name, 0, imm_kind[size], rm_kind[size], RK_NONE);
		sprintf(name, "mov%c", suffixes[size]);
		add_form(name, 0, reg_kind[size], rm_kind[size], RK_NONE);
		add_form(name, 0, RK_M, reg_kind[size], RK_NONE);
		add_form(name, 0, imm_kind[size], rm_kind[size], RK_NONE);
	}

	/* The one-operand instructions in the three sizes; inc, dec, neg and not also with lock. */
	for (index = 0;
	     index < 8;
	     index++) {
		for (size = 0;
		     size < 3;
		     size++) {
			if (index >= 4 && size != 2)
				continue;
			sprintf(name, "%s%c", unary_names[index], suffixes[size]);
			add_form(name, 0, rm_kind[size], RK_NONE, RK_NONE);
			if (index < 4)
				add_form(name, 1, RK_M, RK_NONE, RK_NONE);
		}
	}

	/* Multiplication by two and three operands, in 16 and 32 bits. */
	add_form("imulw", 0, RK_RM16, RK_R16, RK_NONE);
	add_form("imull", 0, RK_RM32, RK_R32, RK_NONE);
	add_form("imulw", 0, RK_I16, RK_RM16, RK_R16);
	add_form("imull", 0, RK_I32, RK_RM32, RK_R32);

	/* The shifts by a count and by %cl in the three sizes, and the double shifts. */
	for (index = 0;
	     index < 3;
	     index++) {
		for (size = 0;
		     size < 3;
		     size++) {
			sprintf(name, "%s%c", shift_names[index], suffixes[size]);
			add_form(name, 0, RK_COUNT8, rm_kind[size], RK_NONE);
			add_form(name, 0, RK_CL, rm_kind[size], RK_NONE);
		}
	}
	add_form("shldl", 0, RK_COUNT8, RK_R32, RK_RM32);
	add_form("shrdl", 0, RK_COUNT8, RK_R32, RK_RM32);

	/* Extensions, address, push and pop, byte swap. */
	for (index = 0;
	     index < 6;
	     index++)
		add_form(extend_names[index], 0, extend_source[index], extend_destination[index], RK_NONE);
	add_form("leal", 0, RK_M, RK_R32, RK_NONE);
	add_form("pushl", 0, RK_R32, RK_NONE, RK_NONE);
	add_form("pushl", 0, RK_I32, RK_NONE, RK_NONE);
	add_form("pushl", 0, RK_M, RK_NONE, RK_NONE);
	add_form("popl", 0, RK_R32, RK_NONE, RK_NONE);
	add_form("popl", 0, RK_M, RK_NONE, RK_NONE);
	add_form("bswapl", 0, RK_R32, RK_NONE, RK_NONE);

	/* Exchange and the atomic read-modify-writes, with and without lock, in the three sizes; and the 8-byte compare and exchange. */
	for (index = 0;
	     index < 3;
	     index++) {
		for (size = 0;
		     size < 3;
		     size++) {
			sprintf(name, "%s%c", atomic_names[index], suffixes[size]);
			add_form(name, 0, reg_kind[size], rm_kind[size], RK_NONE);
			add_form(name, 1, reg_kind[size], RK_M, RK_NONE);
		}
	}
	add_form("cmpxchg8b", 0, RK_M, RK_NONE, RK_NONE);
	add_form("cmpxchg8b", 1, RK_M, RK_NONE, RK_NONE);

	/* The sixteen conditions: conditional jumps, byte sets and conditional moves. */
	for (condition = 0;
	     condition < 16;
	     condition++) {
		sprintf(name, "j%s", rt_conditions[condition]);
		add_form(name, 0, RK_REL, RK_NONE, RK_NONE);
		sprintf(name, "set%s", rt_conditions[condition]);
		add_form(name, 0, RK_RM8, RK_NONE, RK_NONE);
		sprintf(name, "cmov%sl", rt_conditions[condition]);
		add_form(name, 0, RK_RM32, RK_R32, RK_NONE);
	}

	/* Jumps and calls, direct and indirect. */
	add_form("jmp", 0, RK_REL, RK_NONE, RK_NONE);
	add_form("jmp", 0, RK_IND, RK_NONE, RK_NONE);
	add_form("call", 0, RK_REL, RK_NONE, RK_NONE);
	add_form("call", 0, RK_IND, RK_NONE, RK_NONE);

	/* The instructions with no operand, return with a count, and int. */
	for (index = 0;
	     index < ZC_COUNTOF(none_names);
	     index++)
		add_form(none_names[index], 0, RK_NONE, RK_NONE, RK_NONE);
	add_form("ret", 0, RK_COUNT16, RK_NONE, RK_NONE);
	add_form("int", 0, RK_COUNT8, RK_NONE, RK_NONE);

	/* The x87 instructions with a memory operand. */
	for (index = 0;
	     index < ZC_COUNTOF(x87_memory);
	     index++)
		add_form(x87_memory[index], 0, RK_M, RK_NONE, RK_NONE);
	add_form("fnstsw", 0, RK_AX, RK_NONE, RK_NONE);

	/* The x87 arithmetic: memory in 32 and 64 bits (the s and l suffixes), and the register forms with %st on either side and the popping forms. */
	for (index = 0;
	     index < ZC_COUNTOF(x87_arith);
	     index++) {
		sprintf(name, "%ss", x87_arith[index]);
		add_form(name, 0, RK_M, RK_NONE, RK_NONE);
		sprintf(name, "%sl", x87_arith[index]);
		add_form(name, 0, RK_M, RK_NONE, RK_NONE);
		add_form(x87_arith[index], 0, RK_STI, RK_ST0, RK_NONE);
		add_form(x87_arith[index], 0, RK_ST0, RK_STI, RK_NONE);
		sprintf(name, "%sp", x87_arith[index]);
		add_form(name, 0, RK_ST0, RK_STI, RK_NONE);
	}

	/* The x87 instructions with one stack register, and the compares that set the flags. */
	for (index = 0;
	     index < ZC_COUNTOF(x87_register);
	     index++)
		add_form(x87_register[index], 0, RK_STI, RK_NONE, RK_NONE);
	add_form("fucomip", 0, RK_STI, RK_ST0, RK_NONE);
	add_form("fcomip", 0, RK_STI, RK_ST0, RK_NONE);
}

/*
 * Prints one round-trip failure in full, until the limit; the failures after that are only counted.
 */
static void
report_roundtrip(
	const char *what,
	const char *text,
	const unsigned char *bytes,
	unsigned length,
	const char *other)
{
	unsigned index;

	/* Past the limit the failure is counted and not printed. */
	if (rt_mismatches + rt_refused > RT_REPORT_LIMIT)
		return;

	/* The kind of failure, the text, the bytes and what came back. */
	fprintf(stderr, "roundtrip: %s: [%s] bytes", what, text);
	for (index = 0;
	     index < length;
	     index++)
		fprintf(stderr, " %02X", (unsigned)bytes[index]);
	fprintf(stderr, " other [%s]\n", other);
}

/*
 * Writes the text of an instruction with two operands, "name\tfirst, second", with the operands in the other order, or an empty string when the text is not of that form.
 */
static void
swap_exchange_operands(
	const char *text,
	char *out,
	size_t size)
{
	const char *comma;
	size_t head;

	out[0] = '\0';
	comma = strstr(text, ", ");
	if (comma == NULL || strchr(text, '\t') == NULL || strchr(text, '(') != NULL)
		return;
	head = (size_t)(strchr(text, '\t') - text) + 1;
	if (head >= (size_t)(comma - text) || (size_t)(comma - text) + 2 >= strlen(text))
		return;
	if (head + strlen(comma + 2) + 2 + (size_t)(comma - text - head) + 1 > size)
		return;
	memcpy(out, text, head);
	strcpy(out + head, comma + 2);
	strcat(out, ", ");
	strncat(out, text + head, (size_t)(comma - text) - head);
}

/*
 * Builds one instruction of a form with random operands, and sends it round: text, bytes, text again, bytes again.
 */
static void
run_roundtrip_case(
	const struct rt_form *form)
{
	struct i386_asm_inst inst;
	char text[TEXT_SIZE];
	char decoded[TEXT_SIZE];
	char swapped[TEXT_SIZE];
	unsigned char bytes[RT_BYTES_SIZE];
	unsigned char again[RT_BYTES_SIZE];
	unsigned length;
	unsigned again_length;
	unsigned decoded_length;
	unsigned index;
	int status;

	/* Builds the instruction with random operands of the form's kinds. */
	rt_cases++;
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = form->mnemonic;
	inst.lock = form->lock;
	for (index = 0;
	     index < 3 && form->kind[index] != RK_NONE;
	     index++) {
		inst.op[index] = rt_operand(form->kind[index]);
		inst.operand_count = index + 1;
	}

	/* Writes its canonical text. */
	status = i386_format_inst(&inst, text, sizeof(text));
	if (status != 0) {
		rt_mismatches++;
		report_roundtrip("the formatter refused", form->mnemonic, NULL, 0, "");
		return;
	}

	/* The exchange of the accumulator with itself is the one-byte no-operation, which the decoder writes as nop (and refuses with the operand-size prefix). */
	if (strcmp(text, "xchgl\t%eax, %eax") == 0 || strcmp(text, "xchgw\t%ax, %ax") == 0) {
		rt_cases--;
		return;
	}

	/* Assembles the text; a refusal of a form the encoder documents is a failure of its own. */
	length = 0;
	status = assemble_one(text, bytes, sizeof(bytes), &length);
	if (status != 0) {
		rt_refused++;
		report_roundtrip("the assembler refused", text, NULL, 0, "");
		return;
	}

	/* The decoder reads the bytes back as one instruction of exactly that length. */
	decoded_length = 0;
	decoded[0] = '\0';
	status = decode_exact(bytes, length, decoded, sizeof(decoded), &decoded_length);
	if (status != 0) {
		rt_mismatches++;
		report_roundtrip("the decoder refused", text, bytes, length, "");
		return;
	}
	if (decoded_length != length) {
		rt_mismatches++;
		report_roundtrip("the decoder used another length", text, bytes, length, decoded);
		return;
	}

	/* The exchange of two registers is symmetric, and the decoder writes the registers in the order of the manual while the assembler takes the second operand as the register field: the decoder's text is the same instruction with its operands in the other order. */
	if (strcmp(decoded, text) != 0 && strncmp(text, "xchg", 4) == 0)
		swap_exchange_operands(decoded, swapped, sizeof(swapped));
	else
		swapped[0] = '\0';
	if (swapped[0] != '\0' && strcmp(swapped, text) == 0)
		strcpy(decoded, swapped);

	/* Its text is the text that was assembled. */
	if (strcmp(decoded, text) != 0) {
		rt_mismatches++;
		report_roundtrip("the decoder wrote another text", text, bytes, length, decoded);
		return;
	}

	/* Assembling the decoder's text gives the same bytes again. */
	again_length = 0;
	status = assemble_one(decoded, again, sizeof(again), &again_length);
	if (status != 0 || again_length != length || memcmp(again, bytes, length) != 0) {
		rt_mismatches++;
		report_roundtrip("the second assembly differs", decoded, again, again_length, text);
		return;
	}
}

/*
 * Checks that the instructions of every form survive a round trip.
 *
 * Instructions with random operands are built from the table of forms with a generator of a fixed seed, written as canonical text, assembled, decoded, and assembled again.  The decoder's text must be the text that was assembled and the second assembly must give the same bytes.
 */
static void
test_roundtrip_random(void)
{
	unsigned long case_index;

	/* Seeds the generator, builds the forms, and sets up the assembler. */
	rt_state = 0x2545F491UL;
	rt_cases = 0;
	rt_mismatches = 0;
	rt_refused = 0;
	make_roundtrip_ops();
	build_forms();
	CHECK(rt_form_count >= 300);

	/* Runs each form in turn until enough instructions have been built. */
	for (case_index = 0;
	     case_index < ROUNDTRIP_CASES + rt_form_count;
	     case_index++)
		run_roundtrip_case(&rt_forms[case_index % rt_form_count]);

	/* Every instruction must come back; the count is printed so that a run that built too few is seen. */
	printf("test_roundtrip_random: %lu instructions of %u forms, %lu mismatches, %lu refused by the assembler\n",
		rt_cases, rt_form_count, rt_mismatches, rt_refused);
	CHECK(rt_cases >= ROUNDTRIP_CASES);
	CHECK_U64(rt_mismatches, 0);
	CHECK_U64(rt_refused, 0);
}

/*
 * Checks a table of encodings the encoder does not write: each decodes to its text, the text assembles to the encoder's bytes, and those decode to the same text.
 */
static void
check_alt_vectors(
	const struct alt_vector *vectors,
	size_t count,
	const char *group)
{
	size_t vector_index;
	unsigned char bytes[INSTRUCTION_SIZE];
	unsigned char expected[INSTRUCTION_SIZE];
	unsigned char assembled[RT_BYTES_SIZE];
	char text[TEXT_SIZE];
	char again[TEXT_SIZE];
	unsigned byte_count;
	unsigned expected_count;
	unsigned assembled_length;
	unsigned inst_length;
	unsigned again_length;
	int status;

	/* Takes each vector in turn. */
	for (vector_index = 0;
	     vector_index < count;
	     vector_index++) {
		byte_count = hex_bytes(vectors[vector_index].bytes, bytes);
		expected_count = hex_bytes(vectors[vector_index].encoder_bytes, expected);

		/* The unusual encoding decodes to the text, using all its bytes. */
		inst_length = 0;
		text[0] = '\0';
		status = decode_exact(bytes, byte_count, text, sizeof(text), &inst_length);
		CHECK_I64(status, 0);
		if (status != 0) {
			fprintf(stderr, "%s: [%s] is refused (%s)\n", group, vectors[vector_index].bytes, vectors[vector_index].derivation);
			continue;
		}
		if (strcmp(text, vectors[vector_index].text) != 0)
			fprintf(stderr, "%s: [%s] decodes to \"%s\", expected \"%s\" (%s)\n", group, vectors[vector_index].bytes, text, vectors[vector_index].text, vectors[vector_index].derivation);
		CHECK_STR(text, vectors[vector_index].text);
		CHECK_U64(inst_length, byte_count);

		/* The text assembles to the encoder's bytes. */
		assembled_length = 0;
		status = assemble_one(vectors[vector_index].text, assembled, sizeof(assembled), &assembled_length);
		CHECK_I64(status, 0);
		if (status != 0) {
			fprintf(stderr, "%s: \"%s\" is not assembled (%s)\n", group, vectors[vector_index].text, vectors[vector_index].derivation);
			continue;
		}
		if (assembled_length != expected_count || memcmp(assembled, expected, expected_count) != 0)
			fprintf(stderr, "%s: \"%s\" assembles to other bytes than [%s] (%s)\n", group, vectors[vector_index].text, vectors[vector_index].encoder_bytes, vectors[vector_index].derivation);
		CHECK_U64(assembled_length, expected_count);
		CHECK_MEM(assembled, expected, expected_count);

		/* The encoder's bytes decode to the same text. */
		again_length = 0;
		again[0] = '\0';
		status = decode_exact(assembled, assembled_length, again, sizeof(again), &again_length);
		CHECK_I64(status, 0);
		CHECK_STR(again, vectors[vector_index].text);
		CHECK_U64(again_length, assembled_length);
	}
}

/*
 * Tells whether an opcode of the one-byte map (two_byte 0) or of the 0F map (two_byte 1) takes a ModRM byte, for the opcodes of the subset.
 *
 * Values referenced: [SDM2] Appendix A Tables A-2 and A-3 (the opcodes that take a ModRM byte) and Table A-6.
 */
static int
opcode_has_modrm(
	unsigned two_byte,
	unsigned opcode)
{
	/* The 0F map: the conditional moves and sets, the double shifts, imul, the exchanges and the extensions. */
	if (two_byte != 0) {
		if (opcode >= 0x40 && opcode <= 0x4F)
			return 1;
		if (opcode >= 0x90 && opcode <= 0x9F)
			return 1;
		switch (opcode) {
		case 0xA4: case 0xA5: case 0xAC: case 0xAD: case 0xAF:
		case 0xB0: case 0xB1: case 0xB6: case 0xB7: case 0xBE: case 0xBF:
		case 0xC0: case 0xC1: case 0xC7:
			return 1;
		default:
			return 0;
		}
	}

	/* The ALU operations with an operand in ModRM: 00 to 03 and the like in each row of eight below 40. */
	if (opcode < 0x40 && (opcode & 7U) < 4)
		return 1;

	/* The other opcodes of the one-byte map that take one. */
	switch (opcode) {
	case 0x69: case 0x6B:
	case 0x80: case 0x81: case 0x83: case 0x84: case 0x85: case 0x86: case 0x87:
	case 0x88: case 0x89: case 0x8A: case 0x8B: case 0x8D: case 0x8F:
	case 0xC0: case 0xC1: case 0xC6: case 0xC7:
	case 0xD0: case 0xD1: case 0xD2: case 0xD3:
	case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF:
	case 0xF6: case 0xF7: case 0xFE: case 0xFF:
		return 1;
	default:
		return 0;
	}
}

/*
 * Tells whether two byte strings are the same instruction with its prefixes (operand size, lock, the GS override) written in another order.
 *
 * Values referenced: [SDM2] 2.1.1 (the prefixes of the groups may be in any order).
 */
static int
prefixes_reordered(
	const unsigned char *bytes,
	unsigned length,
	const unsigned char *other,
	unsigned other_length)
{
	unsigned count;
	unsigned other_count;
	unsigned index;
	unsigned seen[256];

	/* Counts the prefixes at the start of each string. */
	count = 0;
	while (count < length && (bytes[count] == 0x66 || bytes[count] == 0xF0 || bytes[count] == 0x65))
		count++;
	other_count = 0;
	while (other_count < other_length && (other[other_count] == 0x66 || other[other_count] == 0xF0 || other[other_count] == 0x65))
		other_count++;

	/* The same number of prefixes and the same rest. */
	if (count != other_count || length != other_length || count == 0)
		return 0;
	if (memcmp(bytes + count, other + count, length - count) != 0)
		return 0;

	/* The same prefixes, in whatever order. */
	memset(seen, 0, sizeof(seen));
	for (index = 0;
	     index < count;
	     index++) {
		seen[bytes[index]]++;
		seen[other[index]]--;
	}
	for (index = 0;
	     index < 256;
	     index++) {
		if (seen[index] != 0)
			return 0;
	}

	/* The prefixes are the same set. */
	return 1;
}

/*
 * Names why the bytes of a decoded instruction may differ from the bytes the encoder writes for it, or returns NULL when they are not one of the encodings the encoder does not write.
 *
 * The encodings are those whose prefixes are in another order, a jump with a long displacement to a target the short form reaches, the other direction of an operation between two registers, the second of the two opcodes of an x87 operation on %st with itself, a SIB byte with no index, a displacement or an immediate wider than its value needs, a register moved or pushed through ModRM, and the alias of TEST.
 *
 * Values referenced: [SDM2] 2.1.5 Tables 2-2 and 2-3 (ModRM, SIB and displacement), Appendix A Table A-2 (the opcodes) and Table A-6 (the groups 1, 3, 5 and 11).
 */
static const char *
explain_difference(
	const unsigned char *bytes,
	unsigned length,
	const unsigned char *written,
	unsigned written_length)
{
	unsigned position;
	unsigned two_byte;
	unsigned opcode;
	unsigned modrm;
	unsigned modrm_position;
	unsigned mod;
	unsigned reg;
	unsigned rm;
	unsigned sib;
	unsigned base;
	unsigned field;
	unsigned immediate_size;
	unsigned long value;
	unsigned index;

	/* The same prefixes in another order are the same instruction. */
	if (prefixes_reordered(bytes, length, written, written_length) != 0)
		return "prefixes in another order";

	/* Skips the prefixes the subset has: operand size, lock and the GS override. */
	position = 0;
	while (position < length && (bytes[position] == 0x66 || bytes[position] == 0xF0 || bytes[position] == 0x65))
		position++;
	if (position >= length)
		return NULL;

	/* The opcode, with the escape of the 0F map. */
	two_byte = 0;
	opcode = bytes[position];
	if (opcode == 0x0F && position + 1 < length) {
		two_byte = 1;
		opcode = bytes[position + 1];
	}

	/* A jump with a long displacement to a target the short form reaches is written with the short form of the same condition and target. */
	if (two_byte == 0 && opcode == 0xE9) {
		if (written_short_branch(bytes, length, position, two_byte, opcode, written, written_length) != 0)
			return "jump with a 32-bit displacement to a target the short form reaches (E9)";
		return NULL;
	}
	if (two_byte != 0 && (opcode & 0xF0U) == 0x80U) {
		if (written_short_branch(bytes, length, position, two_byte, opcode, written, written_length) != 0)
			return "conditional jump with a 32-bit displacement to a target the short form reaches";
		return NULL;
	}

	/* INT with the count 3 is the one-byte INT3. */
	if (two_byte == 0 && opcode == 0xCD && length == position + 2 && bytes[position + 1] == 3U)
		return "INT 3 written with its immediate";

	/* A shift by one with the count in a byte (C0 and C1) is written by the opcodes of the shift by one. */
	if (two_byte == 0 && (opcode == 0xC0 || opcode == 0xC1) && bytes[length - 1] == 1U && length > position + 2)
		return "shift by one with a count";

	/* A push of an immediate of four bytes that fits a signed byte is written with the byte form. */
	if (two_byte == 0 && opcode == 0x68 && length == position + 5) {
		value = (unsigned long)bytes[position + 1] | ((unsigned long)bytes[position + 2] << 8) | ((unsigned long)bytes[position + 3] << 16) | ((unsigned long)bytes[position + 4] << 24);
		if (value <= 0x7FUL || value >= 0xFFFFFF80UL)
			return "immediate of four bytes that fits one";
	}

	/* An ALU operation on the accumulator with an immediate of two or four bytes that fits a signed byte is written with 83 /n ib. */
	if (two_byte == 0 && opcode < 0x40 && (opcode & 7U) == 5U) {
		immediate_size = 4;
		if (position > 0 && bytes[0] == 0x66)
			immediate_size = 2;
		if (length == position + 1 + immediate_size) {
			value = 0;
			for (index = 0;
			     index < immediate_size;
			     index++)
				value |= (unsigned long)bytes[position + 1 + index] << (8 * index);
			if (immediate_size == 2 && (value <= 0x7FUL || value >= 0xFF80UL))
				return "immediate of a word that fits a byte";
			if (immediate_size == 4 && (value <= 0x7FUL || value >= 0xFFFFFF80UL))
				return "immediate of four bytes that fits one";
		}
	}

	/* The rest are in the operands of an instruction with a ModRM byte. */
	if (opcode_has_modrm(two_byte, opcode) == 0)
		return NULL;
	modrm_position = position + 1 + two_byte;
	if (modrm_position >= length)
		return NULL;
	modrm = bytes[modrm_position];
	mod = modrm >> 6;
	reg = (modrm >> 3) & 7U;
	rm = modrm & 7U;

	/* An operation between two registers has two opcodes, one for each direction: the encoder writes the one with the destination in ModRM's rm field. */
	if (two_byte == 0 && mod == 3 && ((opcode & 0xC6U) == 0x02U || (opcode & 0xFEU) == 0x8AU))
		return "operation between two registers in the direction the encoder does not write";

	/* The accumulator has opcodes of its own: INC and DEC (FF /0 and /1) of a register, an ALU operation or TEST on it with an immediate (80, 81, F6 and F7), the exchange with it, and the moves between it and an absolute address (88 to 8B with ModRM 00:000:101). */
	if (two_byte == 0 && mod == 3 && opcode == 0xFF && reg < 2U)
		return "INC or DEC of a register through ModRM";
	if (two_byte == 0 && mod == 3 && rm == 0 && (opcode == 0x80 || opcode == 0x81))
		return "ALU operation on the accumulator through ModRM";
	if (two_byte == 0 && mod == 3 && rm == 0 && (opcode == 0xF6 || opcode == 0xF7) && reg < 2U)
		return "TEST of the accumulator through ModRM";
	if (two_byte == 0 && mod == 3 && opcode == 0x87 && (reg == 0 || rm == 0))
		return "exchange with the accumulator through ModRM";
	if (two_byte == 0 && mod == 0 && rm == 5 && reg == 0 && opcode >= 0x88 && opcode <= 0x8B)
		return "move of the accumulator to or from an absolute address through ModRM";

	/* The exchange of two registers is symmetric: the encoder takes the second operand as the register field. */
	if (two_byte == 0 && mod == 3 && (opcode == 0x86 || opcode == 0x87))
		return "exchange of two registers with the operands in the other order";

	/* An x87 operation on %st with itself is DC /r and D8 /r alike. */
	if (two_byte == 0 && opcode == 0xDC && mod == 3 && rm == 0)
		return "x87 operation of %st on itself with the DC opcode";

	/* A register moved to or from a register is written through the opcode with the register in the opcode (the immediate move, push and pop) and not through ModRM. */
	if (two_byte == 0 && mod == 3 && (opcode == 0xC6 || opcode == 0xC7) && reg == 0)
		return "immediate move to a register through ModRM";
	if (two_byte == 0 && mod == 3 && opcode == 0xFF && reg == 6)
		return "push of a register through ModRM";
	if (two_byte == 0 && mod == 3 && opcode == 0x8F && reg == 0)
		return "pop of a register through ModRM";

	/* TEST has an alias in the group 3: /1 is the same instruction as /0. */
	if (two_byte == 0 && (opcode == 0xF6 || opcode == 0xF7) && reg == 1)
		return "alias of TEST in the group 3";

	/* The SIB byte, when ModRM has one: with no index it is the base alone, which ModRM says without a SIB byte unless the base is %esp. */
	field = modrm_position + 1;
	base = rm;
	if (mod != 3 && rm == 4 && field < length) {
		sib = bytes[field];
		base = sib & 7U;
		field++;
		if (((sib >> 3) & 7U) == 4U && sib != 0x24U)
			return "SIB byte with no index";
	}

	/* A displacement of a byte that is zero is left out, except from %ebp, which has no form without one. */
	if (mod == 1 && field < length && bytes[field] == 0 && base != 5U)
		return "displacement of zero";

	/* A displacement of four bytes that fits a signed byte is written as one byte. */
	if (mod == 2 && field + 4 <= length) {
		value = (unsigned long)bytes[field] | ((unsigned long)bytes[field + 1] << 8) | ((unsigned long)bytes[field + 2] << 16) | ((unsigned long)bytes[field + 3] << 24);
		if (value <= 0x7FUL || value >= 0xFFFFFF80UL)
			return "displacement of four bytes that fits one";
	}

	/* An immediate of two or four bytes that fits a signed byte is written as one byte (81 and 69 against 83 and 6B), the accumulator forms (05, 0D, ... 3D) included. */
	if (two_byte == 0 && (opcode == 0x81 || opcode == 0x69)) {
		immediate_size = 4;
		if (position > 0 && bytes[0] == 0x66)
			immediate_size = 2;
		if (length >= immediate_size) {
			value = 0;
			for (index = 0;
			     index < immediate_size;
			     index++)
				value |= (unsigned long)bytes[length - immediate_size + index] << (8 * index);
			if (immediate_size == 2) {
				if (value <= 0x7FUL || value >= 0xFF80UL)
					return "immediate of a word that fits a byte";
			} else if (value <= 0x7FUL || value >= 0xFFFFFF80UL) {
				return "immediate of four bytes that fits one";
			}
		}
	}

	/* No encoding of the table. */
	return NULL;
}

/*
 * Tells whether written is the short form of the long jump in bytes: the same prefixes, EB for E9 or 70+cc for 0F 80+cc, and a byte displacement to the same target.  1 when it is, 0 when it is not.
 *
 * Values referenced: [SDM2] JMP and Jcc (EB cb, 70+cc cb, E9 cd, 0F 80+cc cd; the displacement counts from the end of the instruction).
 */
static int
written_short_branch(
	const unsigned char *bytes,
	unsigned length,
	unsigned position,
	unsigned two_byte,
	unsigned opcode,
	const unsigned char *written,
	unsigned written_length)
{
	unsigned displacement_position;
	unsigned displacement_size;
	unsigned short_opcode;
	uint32_t displacement;
	uint32_t short_displacement;
	uint32_t mask;
	uint32_t long_target;
	uint32_t short_target;
	unsigned index;

	/* The short form is the same prefixes, an opcode and a byte. */
	if (written_length != position + 2)
		return 0;
	if (memcmp(written, bytes, position) != 0)
		return 0;
	short_opcode = 0xEBU;
	if (two_byte != 0)
		short_opcode = 0x70U | (opcode & 0x0FU);
	if (written[position] != short_opcode)
		return 0;

	/* The long displacement is the rest of the instruction: four bytes, or two under the operand-size prefix. */
	displacement_position = position + 1 + two_byte;
	if (displacement_position >= length)
		return 0;
	displacement_size = length - displacement_position;
	if (displacement_size != 2 && displacement_size != 4)
		return 0;
	displacement = 0;
	for (index = 0;
	     index < displacement_size;
	     index++)
		displacement |= (uint32_t)bytes[displacement_position + index] << (8 * index);
	mask = 0xFFFFFFFFU;
	if (displacement_size == 2) {
		mask = 0xFFFFU;
		if ((displacement & 0x8000U) != 0)
			displacement |= 0xFFFF0000U;
	}

	/* Both are counted from the start of the instruction, in the width of the instruction pointer. */
	long_target = (uint32_t)length + displacement;
	short_displacement = written[position + 1];
	if ((short_displacement & 0x80U) != 0)
		short_displacement |= 0xFFFFFF00U;
	short_target = (uint32_t)written_length + short_displacement;
	if (((long_target ^ short_target) & mask) != 0)
		return 0;

	/* Succeeded: the same jump, short. */
	return 1;
}

/*
 * Decodes random bytes, and assembles whatever decodes: the text must assemble, decode to the same text and assemble to the same bytes again; the bytes are those that were decoded unless they are one of the encodings the encoder does not write.
 */
static void
run_random_roundtrip_bytes(void)
{
	unsigned char bytes[INSTRUCTION_SIZE];
	unsigned char assembled[RT_BYTES_SIZE];
	unsigned char again[RT_BYTES_SIZE];
	char text[TEXT_SIZE];
	char decoded[TEXT_SIZE];
	char swapped[TEXT_SIZE];
	int exchanged;
	unsigned long case_index;
	unsigned long accepted;
	unsigned long identical;
	unsigned long explained;
	unsigned long unexplained;
	unsigned long failures;
	unsigned length;
	unsigned assembled_length;
	unsigned again_length;
	unsigned decoded_length;
	unsigned index;
	uint32_t draw;
	const char *reason;
	int status;

	/* Seeds the generator. */
	rt_state = 0x1B873593UL;
	accepted = 0;
	identical = 0;
	explained = 0;
	unexplained = 0;
	failures = 0;

	/* Takes each random string in turn. */
	for (case_index = 0;
	     case_index < ROUNDTRIP_BYTE_CASES;
	     case_index++) {
		for (index = 0;
		     index < 15;
		     index++)
			bytes[index] = (unsigned char)(rt_next() >> 11);

		/* Some strings start with a prefix or an escape, so that the longer encodings and the x87 are reached. */
		draw = rt_below(10);
		if (draw == 0)
			bytes[0] = 0x0F;
		else if (draw == 1)
			bytes[0] = (unsigned char)(0xD8 + rt_below(8));
		else if (draw == 2)
			bytes[0] = 0x66;
		else if (draw == 3)
			bytes[0] = 0xF0;

		/* Decodes 15 bytes; most strings are outside the subset. */
		length = 0;
		text[0] = '\0';
		status = decode_exact(bytes, 15, text, sizeof(text), &length);
		if (status != 0)
			continue;
		accepted++;

		/* The decoder's text assembles. */
		assembled_length = 0;
		status = assemble_one(text, assembled, sizeof(assembled), &assembled_length);
		if (status != 0) {
			failures++;
			if (failures <= RT_REPORT_LIMIT) {
				fprintf(stderr, "roundtrip bytes: the assembler refused [%s] decoded from", text);
				for (index = 0;
				     index < length;
				     index++)
					fprintf(stderr, " %02X", (unsigned)bytes[index]);
				fprintf(stderr, "\n");
			}
			continue;
		}

		/* The exchange of the accumulator with itself is written as the one-byte no-operation, which the decoder reads as nop (and refuses with the operand-size prefix). */
		if (strcmp(text, "xchgl\t%eax, %eax") == 0 || strcmp(text, "xchgw\t%ax, %ax") == 0) {
			explained++;
			continue;
		}

		/* The bytes it gives decode to the same text, with all their length. */
		decoded_length = 0;
		decoded[0] = '\0';
		status = decode_exact(assembled, assembled_length, decoded, sizeof(decoded), &decoded_length);
		exchanged = 0;
		if (status == 0 && decoded_length == assembled_length && strncmp(text, "xchg", 4) == 0 && strcmp(decoded, text) != 0) {
			swap_exchange_operands(decoded, swapped, sizeof(swapped));
			if (strcmp(swapped, text) == 0)
				exchanged = 1;
		}
		if (exchanged == 0 && (status != 0 || decoded_length != assembled_length || strcmp(decoded, text) != 0)) {
			failures++;
			if (failures <= RT_REPORT_LIMIT)
				fprintf(stderr, "roundtrip bytes: [%s] assembles to bytes that decode to [%s]\n", text, decoded);
			continue;
		}

		/* The text assembles to the same bytes every time; the exchange of two registers is written with the registers in the order of the manual by the decoder and with the second operand as the register field by the assembler, so its text comes back with the registers swapped. */
		again_length = 0;
		status = assemble_one(decoded, again, sizeof(again), &again_length);
		if (exchanged == 0 && (status != 0 || again_length != assembled_length || memcmp(again, assembled, assembled_length) != 0)) {
			failures++;
			if (failures <= RT_REPORT_LIMIT)
				fprintf(stderr, "roundtrip bytes: [%s] assembles to different bytes the second time\n", text);
			continue;
		}

		/* The decoded bytes are the bytes the encoder writes, or one of the encodings it does not write. */
		if (assembled_length == length && memcmp(assembled, bytes, length) == 0) {
			identical++;
			continue;
		}
		reason = explain_difference(bytes, length, assembled, assembled_length);
		if (reason != NULL) {
			explained++;
			continue;
		}
		unexplained++;
		if (unexplained <= RT_REPORT_LIMIT) {
			fprintf(stderr, "roundtrip bytes: [%s] from", text);
			for (index = 0;
			     index < length;
			     index++)
				fprintf(stderr, " %02X", (unsigned)bytes[index]);
			fprintf(stderr, " is written");
			for (index = 0;
			     index < assembled_length;
			     index++)
				fprintf(stderr, " %02X", (unsigned)assembled[index]);
			fprintf(stderr, "\n");
		}
	}

	/* The counts. */
	printf("test_roundtrip_bytes: %lu of %lu strings decoded: %lu written back identically, %lu in an encoding the encoder does not write, %lu in another form, %lu failures\n",
		accepted, ROUNDTRIP_BYTE_CASES, identical, explained, unexplained, failures);
	CHECK(accepted > ROUNDTRIP_BYTE_CASES / 20);
	CHECK_U64(failures, 0);
	CHECK_U64(unexplained, 0);
}

/*
 * Checks the encodings the encoder does not write, the branches that wrap, and random bytes through the assembler.
 */
static void
test_roundtrip_bytes(void)
{
	/* The set-up of the round trip of instructions may not have run. */
	if (rt_diagnostic_stream == NULL)
		make_roundtrip_ops();

	/* Each alternative encoding means the same as the encoder's own. */
	check_alt_vectors(alt_vectors, ZC_COUNTOF(alt_vectors), "alternative");
	CHECK(ZC_COUNTOF(alt_vectors) >= 40);

	/* A branch that wraps past an end of the address space is written back unchanged. */
	check_alt_vectors(wrap_vectors, ZC_COUNTOF(wrap_vectors), "wrap");

	/* Random bytes that decode come back through the assembler. */
	run_random_roundtrip_bytes();
}
