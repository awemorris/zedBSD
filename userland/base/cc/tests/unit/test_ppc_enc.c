/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the PowerPC encoder, in the 32-bit and the 64-bit mode, against words worked out by hand from the instruction formats.
 *
 * Each expected word is built from the fields of the instruction's format in
 * the Power ISA Book I (the primary opcode in bits 0..5, then the register,
 * immediate and extended-opcode fields at the positions its page gives) and
 * the extended mnemonics of the Programming Environments Manual Appendix F.
 * Each row of a table of vectors says how its word follows.  The host
 * assembler was used afterwards only to compare.
 *
 * Most tests assemble a line of text and compare the bytes and relocations of
 * the resulting object, which tests the operand parser, the encoder and the
 * fixup hooks together.  The tests of the encoder alone call it with parsed
 * operands built by hand.  The assembler core is given the PowerPC targets and
 * the operation table it finds for each CPU, which is made of the hooks of this encoder.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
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
#include "ppc/ppc.h"

/* The longest text or byte string any test builds. */
#define TEXT_SIZE	256

/* The most bytes any test assembles into .text (the range tests assemble tens of megabytes elsewhere). */
#define BYTES_SIZE	64

/* The size of the line the diagnostics of a failed check are formatted into. */
#define MESSAGE_SIZE	1024

/*
 * One text of assembly and the word it assembles to, with how the manual gives it.
 */
struct ppc_vector {
	const char *text;		/* one statement */
	uint32_t word;			/* the expected contents of .text, one big endian word */
	int only64;			/* 1 when the instruction exists only in the 64-bit mode */
	const char *derivation;		/* how the word follows from the manual */
};

/*
 * One text of assembly of several statements, the words it assembles to, and the modes it applies to.
 */
struct ppc_text_vector {
	const char *text;
	const char *words;		/* expected contents of .text as hex words separated by spaces */
	int only64;
	const char *derivation;
};

/*
 * One relocation an assembly is expected to leave in .text.
 */
struct ppc_reloc_vector {
	const char *text;
	int mode64;			/* 1: assembled in the 64-bit mode, 0: in the 32-bit mode */
	const char *words;		/* expected contents of .text */
	uint32_t type;			/* the relocation number */
	uint64_t offset;		/* within .text */
	int64_t addend;
	const char *derivation;
};

/*
 * One case of the fixup writer: a relocation type, the size of its field, a value and what is expected.
 */
struct fixup_case {
	uint32_t type;
	unsigned size;
	int pc_relative;
	int64_t value;
	const char *before;		/* the bytes at the place before the write */
	int status;			/* 0 written, 1 left as a relocation, -1 refused */
	const char *after;		/* the bytes after a write; ignored otherwise */
};

/*
 * One instruction the formatter is given, by mode, mnemonic and operands, and the text it must write.
 */
struct format_case {
	int mode64;
	const char *mnemonic;
	unsigned count;
	struct ppc_asm_operand ops[5];
	const char *expected;
	const char *derivation;
};

/*
 * The assembler core's targets for these tests: the PowerPC targets themselves.
 * They are filled once by main and live to the end of the program.
 */
static const struct zc_target *test_target_32;
static const struct zc_target *test_target_64;

/*
 * The operation tables of these tests: copies of the tables the assembler finds for the two CPUs, one for each mode.
 * They are filled once by main and live to the end of the program.
 */
static struct as_target_ops test_ops_32;
static struct as_target_ops test_ops_64;

/*
 * Where the assembler's messages go in the tests: a scratch file nobody reads.
 */
static FILE *diagnostic_stream;

/*
 * What a failed check says: the text it was about and the two values.
 */
static char check_message[MESSAGE_SIZE];

/*
 * The symbol ids of the pure encoder tests (the assembler would number them from 1).
 */
#define SYM_FOO		1U
#define SYM_BAR		2U

/*
 * Instruction words with the registers and fields the hand-worked rows list.
 *
 * Values referenced: Power ISA Version 3.0B Book I Chapter 1 (instruction
 * formats and field positions) and the instruction pages (opcode, XO), the
 * PowerPC Programming Environments Manuals Chapter 8 and Appendix F.
 * Each row's derivation says which fields it sets.
 */
static const struct ppc_vector ppc_vectors[] = {
	{ "addi %r3, %r4, 5", 0x38640005U, 0, "addi: opcode 14<<26, rD/rS 3<<21, rA 4<<16, imm 5" },
	{ "addi %r31, %r1, -8", 0x3BE1FFF8U, 0, "addi: opcode 14<<26, rD/rS 31<<21, rA 1<<16, imm -8" },
	{ "addi %r0, %r0, 0", 0x38000000U, 0, "addi: opcode 14<<26, rD/rS 0<<21, rA 0<<16, imm 0" },
	{ "addi %r9, %r10, 32767", 0x392A7FFFU, 0, "addi: opcode 14<<26, rD/rS 9<<21, rA 10<<16, imm 32767" },
	{ "addi %r9, %r10, -32768", 0x392A8000U, 0, "addi: opcode 14<<26, rD/rS 9<<21, rA 10<<16, imm -32768" },
	{ "addis %r3, %r4, 1", 0x3C640001U, 0, "addis: opcode 15<<26, rD/rS 3<<21, rA 4<<16, imm 1" },
	{ "addis %r12, %r0, -1", 0x3D80FFFFU, 0, "addis: opcode 15<<26, rD/rS 12<<21, rA 0<<16, imm -1" },
	{ "addis %r30, %r2, 32767", 0x3FC27FFFU, 0, "addis: opcode 15<<26, rD/rS 30<<21, rA 2<<16, imm 32767" },
	{ "addic %r5, %r6, 100", 0x30A60064U, 0, "addic: opcode 12<<26, rD/rS 5<<21, rA 6<<16, imm 100" },
	{ "mulli %r3, %r3, -3", 0x1C63FFFDU, 0, "mulli: opcode 7<<26, rD/rS 3<<21, rA 3<<16, imm -3" },
	{ "mulli %r10, %r11, 12345", 0x1D4B3039U, 0, "mulli: opcode 7<<26, rD/rS 10<<21, rA 11<<16, imm 12345" },
	{ "subfic %r3, %r4, 0", 0x20640000U, 0, "subfic: opcode 8<<26, rD/rS 3<<21, rA 4<<16, imm 0" },
	{ "subfic %r3, %r4, -1", 0x2064FFFFU, 0, "subfic: opcode 8<<26, rD/rS 3<<21, rA 4<<16, imm -1" },
	{ "ori %r3, %r4, 5", 0x60830005U, 0, "ori: opcode 24<<26, rS 4<<21, rA 3<<16, UI 5" },
	{ "ori %r31, %r30, 65535", 0x63DFFFFFU, 0, "ori: opcode 24<<26, rS 30<<21, rA 31<<16, UI 65535" },
	{ "oris %r3, %r4, 5", 0x64830005U, 0, "oris: opcode 25<<26, rS 4<<21, rA 3<<16, UI 5" },
	{ "oris %r31, %r30, 65535", 0x67DFFFFFU, 0, "oris: opcode 25<<26, rS 30<<21, rA 31<<16, UI 65535" },
	{ "xori %r3, %r4, 5", 0x68830005U, 0, "xori: opcode 26<<26, rS 4<<21, rA 3<<16, UI 5" },
	{ "xori %r31, %r30, 65535", 0x6BDFFFFFU, 0, "xori: opcode 26<<26, rS 30<<21, rA 31<<16, UI 65535" },
	{ "xoris %r3, %r4, 5", 0x6C830005U, 0, "xoris: opcode 27<<26, rS 4<<21, rA 3<<16, UI 5" },
	{ "xoris %r31, %r30, 65535", 0x6FDFFFFFU, 0, "xoris: opcode 27<<26, rS 30<<21, rA 31<<16, UI 65535" },
	{ "andi. %r3, %r4, 5", 0x70830005U, 0, "andi.: opcode 28<<26, rS 4<<21, rA 3<<16, UI 5" },
	{ "andi. %r31, %r30, 65535", 0x73DFFFFFU, 0, "andi.: opcode 28<<26, rS 30<<21, rA 31<<16, UI 65535" },
	{ "andis. %r3, %r4, 5", 0x74830005U, 0, "andis.: opcode 29<<26, rS 4<<21, rA 3<<16, UI 5" },
	{ "andis. %r31, %r30, 65535", 0x77DFFFFFU, 0, "andis.: opcode 29<<26, rS 30<<21, rA 31<<16, UI 65535" },
	{ "ori %r0, %r0, 0", 0x60000000U, 0, "ori: opcode 24<<26, rS 0<<21, rA 0<<16, UI 0" },
	{ "cmpi 0, 0, %r3, 0", 0x2C030000U, 0, "cmpi: opcode 11<<26, crfD 0<<23, L 0<<21, rA 3<<16, SI 0" },
	{ "cmpi 1, 0, %r4, -5", 0x2C84FFFBU, 0, "cmpi: opcode 11<<26, crfD 1<<23, L 0<<21, rA 4<<16, SI -5" },
	{ "cmpi 7, 0, %r31, 32767", 0x2F9F7FFFU, 0, "cmpi: opcode 11<<26, crfD 7<<23, L 0<<21, rA 31<<16, SI 32767" },
	{ "cmpi 0, 1, %r3, -1", 0x2C23FFFFU, 1, "cmpi: opcode 11<<26, crfD 0<<23, L 1<<21, rA 3<<16, SI -1" },
	{ "cmpi 2, 1, %r9, 100", 0x2D290064U, 1, "cmpi: opcode 11<<26, crfD 2<<23, L 1<<21, rA 9<<16, SI 100" },
	{ "cmpli 0, 0, %r3, 0", 0x28030000U, 0, "cmpli: opcode 10<<26, crfD 0<<23, L 0<<21, rA 3<<16, UI 0" },
	{ "cmpli 3, 0, %r4, 65535", 0x2984FFFFU, 0, "cmpli: opcode 10<<26, crfD 3<<23, L 0<<21, rA 4<<16, UI 65535" },
	{ "cmpli 0, 1, %r5, 7", 0x28250007U, 1, "cmpli: opcode 10<<26, crfD 0<<23, L 1<<21, rA 5<<16, UI 7" },
	{ "cmp 0, 0, %r3, %r4", 0x7C032000U, 0, "cmp: opcode 31<<26, crfD 0<<23, L 0<<21, rA 3<<16, rB 4<<11, XO 0" },
	{ "cmpl 0, 0, %r3, %r4", 0x7C032040U, 0, "cmpl: opcode 31<<26, crfD 0<<23, L 0<<21, rA 3<<16, rB 4<<11, XO 32<<1" },
	{ "cmp 5, 0, %r6, %r7", 0x7E863800U, 0, "cmp: opcode 31<<26, crfD 5<<23, L 0<<21, rA 6<<16, rB 7<<11, XO 0" },
	{ "cmpl 5, 0, %r6, %r7", 0x7E863840U, 0, "cmpl: opcode 31<<26, crfD 5<<23, L 0<<21, rA 6<<16, rB 7<<11, XO 32<<1" },
	{ "cmp 0, 1, %r8, %r9", 0x7C284800U, 1, "cmp: opcode 31<<26, crfD 0<<23, L 1<<21, rA 8<<16, rB 9<<11, XO 0" },
	{ "cmpl 0, 1, %r8, %r9", 0x7C284840U, 1, "cmpl: opcode 31<<26, crfD 0<<23, L 1<<21, rA 8<<16, rB 9<<11, XO 32<<1" },
	{ "cmpw %r3, %r4", 0x7C032000U, 0, "cmpw = cmp crf 0, L 0" },
	{ "cmplw %r3, %r4", 0x7C032040U, 0, "cmplw = cmpl crf 0, L 0" },
	{ "cmpd %r3, %r4", 0x7C232000U, 1, "cmpd = cmp crf 0, L 1" },
	{ "cmpld %r3, %r4", 0x7C232040U, 1, "cmpld = cmpl crf 0, L 1" },
	{ "cmpw %cr1, %r5, %r6", 0x7C853000U, 0, "cmpw = cmp crf 1, L 0" },
	{ "cmplw %cr1, %r5, %r6", 0x7C853040U, 0, "cmplw = cmpl crf 1, L 0" },
	{ "cmpd %cr1, %r5, %r6", 0x7CA53000U, 1, "cmpd = cmp crf 1, L 1" },
	{ "cmpld %cr1, %r5, %r6", 0x7CA53040U, 1, "cmpld = cmpl crf 1, L 1" },
	{ "cmpwi %r3, 10", 0x2C03000AU, 0, "cmpwi = cmpi crf 0, L 0, SI 10" },
	{ "cmpdi %r3, 10", 0x2C23000AU, 1, "cmpdi = cmpi crf 0, L 1, SI 10" },
	{ "cmpwi %cr2, %r4, -7", 0x2D04FFF9U, 0, "cmpwi = cmpi crf 2, L 0, SI -7" },
	{ "cmpdi %cr2, %r4, -7", 0x2D24FFF9U, 1, "cmpdi = cmpi crf 2, L 1, SI -7" },
	{ "cmplwi %r3, 10", 0x2803000AU, 0, "cmplwi = cmpli crf 0, L 0, UI 10" },
	{ "cmpldi %r3, 10", 0x2823000AU, 1, "cmpldi = cmpli crf 0, L 1, UI 10" },
	{ "cmplwi %cr6, %r4, 65535", 0x2B04FFFFU, 0, "cmplwi = cmpli crf 6, L 0, UI 65535" },
	{ "cmpldi %cr6, %r4, 65535", 0x2B24FFFFU, 1, "cmpldi = cmpli crf 6, L 1, UI 65535" },
	{ "li %r3, 5", 0x38600005U, 0, "li = addi rD,0,SI" },
	{ "li %r0, -1", 0x3800FFFFU, 0, "li = addi rD,0,SI; SI -1 is 0xFFFF" },
	{ "li %r31, 32767", 0x3BE07FFFU, 0, "li, the largest SI" },
	{ "lis %r5, 4660", 0x3CA01234U, 0, "lis = addis rD,0,SI" },
	{ "lis %r5, -32768", 0x3CA08000U, 0, "lis, SI -32768" },
	{ "lis %r6, 65535", 0x3CC0FFFFU, 0, "lis accepts the high half written as 0..65535" },
	{ "la %r3, 8(%r4)", 0x38640008U, 0, "la = addi rD,rA,d" },
	{ "subi %r3, %r4, 5", 0x3864FFFBU, 0, "subi = addi rD,rA,-v" },
	{ "subis %r3, %r4, 2", 0x3C64FFFEU, 0, "subis = addis rD,rA,-v" },
	{ "sub %r3, %r4, %r5", 0x7C652050U, 0, "sub rD,rA,rB = subf rD,rB,rA" },
	{ "mr %r3, %r4", 0x7C832378U, 0, "mr rA,rS = or rA,rS,rS: rS 4<<21, rA 3<<16, rB 4<<11" },
	{ "mr %r31, %r1", 0x7C3F0B78U, 0, "mr = or with rS = rB" },
	{ "not %r3, %r4", 0x7C8320F8U, 0, "not rA,rS = nor rA,rS,rS" },
	{ "nop", 0x60000000U, 0, "nop = ori 0,0,0" },
	{ "trap", 0x7FE00008U, 0, "trap = tw 31,0,0" },
	{ "add %r3, %r4, %r5", 0x7C642A14U, 0, "add: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 266<<1" },
	{ "add %r31, %r30, %r29", 0x7FFEEA14U, 0, "add: opcode 31<<26, rD 31<<21, rA 30<<16, rB 29<<11, XO 266<<1" },
	{ "addc %r3, %r4, %r5", 0x7C642814U, 0, "addc: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 10<<1" },
	{ "addc %r31, %r30, %r29", 0x7FFEE814U, 0, "addc: opcode 31<<26, rD 31<<21, rA 30<<16, rB 29<<11, XO 10<<1" },
	{ "adde %r3, %r4, %r5", 0x7C642914U, 0, "adde: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 138<<1" },
	{ "adde %r31, %r30, %r29", 0x7FFEE914U, 0, "adde: opcode 31<<26, rD 31<<21, rA 30<<16, rB 29<<11, XO 138<<1" },
	{ "subf %r3, %r4, %r5", 0x7C642850U, 0, "subf: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 40<<1" },
	{ "subf %r31, %r30, %r29", 0x7FFEE850U, 0, "subf: opcode 31<<26, rD 31<<21, rA 30<<16, rB 29<<11, XO 40<<1" },
	{ "subfc %r3, %r4, %r5", 0x7C642810U, 0, "subfc: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 8<<1" },
	{ "subfc %r31, %r30, %r29", 0x7FFEE810U, 0, "subfc: opcode 31<<26, rD 31<<21, rA 30<<16, rB 29<<11, XO 8<<1" },
	{ "subfe %r3, %r4, %r5", 0x7C642910U, 0, "subfe: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 136<<1" },
	{ "subfe %r31, %r30, %r29", 0x7FFEE910U, 0, "subfe: opcode 31<<26, rD 31<<21, rA 30<<16, rB 29<<11, XO 136<<1" },
	{ "mullw %r3, %r4, %r5", 0x7C6429D6U, 0, "mullw: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 235<<1" },
	{ "mullw %r31, %r30, %r29", 0x7FFEE9D6U, 0, "mullw: opcode 31<<26, rD 31<<21, rA 30<<16, rB 29<<11, XO 235<<1" },
	{ "mulhw %r3, %r4, %r5", 0x7C642896U, 0, "mulhw: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 75<<1" },
	{ "mulhw %r31, %r30, %r29", 0x7FFEE896U, 0, "mulhw: opcode 31<<26, rD 31<<21, rA 30<<16, rB 29<<11, XO 75<<1" },
	{ "mulhwu %r3, %r4, %r5", 0x7C642816U, 0, "mulhwu: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 11<<1" },
	{ "mulhwu %r31, %r30, %r29", 0x7FFEE816U, 0, "mulhwu: opcode 31<<26, rD 31<<21, rA 30<<16, rB 29<<11, XO 11<<1" },
	{ "divw %r3, %r4, %r5", 0x7C642BD6U, 0, "divw: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 491<<1" },
	{ "divw %r31, %r30, %r29", 0x7FFEEBD6U, 0, "divw: opcode 31<<26, rD 31<<21, rA 30<<16, rB 29<<11, XO 491<<1" },
	{ "divwu %r3, %r4, %r5", 0x7C642B96U, 0, "divwu: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 459<<1" },
	{ "divwu %r31, %r30, %r29", 0x7FFEEB96U, 0, "divwu: opcode 31<<26, rD 31<<21, rA 30<<16, rB 29<<11, XO 459<<1" },
	{ "mulld %r3, %r4, %r5", 0x7C6429D2U, 1, "mulld: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 233<<1" },
	{ "mulhd %r3, %r4, %r5", 0x7C642892U, 1, "mulhd: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 73<<1" },
	{ "mulhdu %r3, %r4, %r5", 0x7C642812U, 1, "mulhdu: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 9<<1" },
	{ "divd %r3, %r4, %r5", 0x7C642BD2U, 1, "divd: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 489<<1" },
	{ "divdu %r3, %r4, %r5", 0x7C642B92U, 1, "divdu: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 457<<1" },
	{ "addze %r3, %r4", 0x7C640194U, 0, "addze: opcode 31<<26, rD 3<<21, rA 4<<16, rB 0, XO 202<<1" },
	{ "addze %r10, %r0", 0x7D400194U, 0, "addze: opcode 31<<26, rD 10<<21, rA 0<<16, rB 0, XO 202<<1" },
	{ "subfze %r3, %r4", 0x7C640190U, 0, "subfze: opcode 31<<26, rD 3<<21, rA 4<<16, rB 0, XO 200<<1" },
	{ "subfze %r10, %r0", 0x7D400190U, 0, "subfze: opcode 31<<26, rD 10<<21, rA 0<<16, rB 0, XO 200<<1" },
	{ "neg %r3, %r4", 0x7C6400D0U, 0, "neg: opcode 31<<26, rD 3<<21, rA 4<<16, rB 0, XO 104<<1" },
	{ "neg %r10, %r0", 0x7D4000D0U, 0, "neg: opcode 31<<26, rD 10<<21, rA 0<<16, rB 0, XO 104<<1" },
	{ "and %r3, %r4, %r5", 0x7C832838U, 0, "and: opcode 31<<26, rS 4<<21, rA 3<<16, rB 5<<11, XO 28<<1" },
	{ "and %r31, %r0, %r30", 0x7C1FF038U, 0, "and: opcode 31<<26, rS 0<<21, rA 31<<16, rB 30<<11, XO 28<<1" },
	{ "andc %r3, %r4, %r5", 0x7C832878U, 0, "andc: opcode 31<<26, rS 4<<21, rA 3<<16, rB 5<<11, XO 60<<1" },
	{ "andc %r31, %r0, %r30", 0x7C1FF078U, 0, "andc: opcode 31<<26, rS 0<<21, rA 31<<16, rB 30<<11, XO 60<<1" },
	{ "or %r3, %r4, %r5", 0x7C832B78U, 0, "or: opcode 31<<26, rS 4<<21, rA 3<<16, rB 5<<11, XO 444<<1" },
	{ "or %r31, %r0, %r30", 0x7C1FF378U, 0, "or: opcode 31<<26, rS 0<<21, rA 31<<16, rB 30<<11, XO 444<<1" },
	{ "xor %r3, %r4, %r5", 0x7C832A78U, 0, "xor: opcode 31<<26, rS 4<<21, rA 3<<16, rB 5<<11, XO 316<<1" },
	{ "xor %r31, %r0, %r30", 0x7C1FF278U, 0, "xor: opcode 31<<26, rS 0<<21, rA 31<<16, rB 30<<11, XO 316<<1" },
	{ "nor %r3, %r4, %r5", 0x7C8328F8U, 0, "nor: opcode 31<<26, rS 4<<21, rA 3<<16, rB 5<<11, XO 124<<1" },
	{ "nor %r31, %r0, %r30", 0x7C1FF0F8U, 0, "nor: opcode 31<<26, rS 0<<21, rA 31<<16, rB 30<<11, XO 124<<1" },
	{ "slw %r3, %r4, %r5", 0x7C832830U, 0, "slw: opcode 31<<26, rS 4<<21, rA 3<<16, rB 5<<11, XO 24<<1" },
	{ "slw %r31, %r0, %r30", 0x7C1FF030U, 0, "slw: opcode 31<<26, rS 0<<21, rA 31<<16, rB 30<<11, XO 24<<1" },
	{ "srw %r3, %r4, %r5", 0x7C832C30U, 0, "srw: opcode 31<<26, rS 4<<21, rA 3<<16, rB 5<<11, XO 536<<1" },
	{ "srw %r31, %r0, %r30", 0x7C1FF430U, 0, "srw: opcode 31<<26, rS 0<<21, rA 31<<16, rB 30<<11, XO 536<<1" },
	{ "sraw %r3, %r4, %r5", 0x7C832E30U, 0, "sraw: opcode 31<<26, rS 4<<21, rA 3<<16, rB 5<<11, XO 792<<1" },
	{ "sraw %r31, %r0, %r30", 0x7C1FF630U, 0, "sraw: opcode 31<<26, rS 0<<21, rA 31<<16, rB 30<<11, XO 792<<1" },
	{ "sld %r3, %r4, %r5", 0x7C832836U, 1, "sld: opcode 31<<26, rS 4<<21, rA 3<<16, rB 5<<11, XO 27<<1" },
	{ "srd %r3, %r4, %r5", 0x7C832C36U, 1, "srd: opcode 31<<26, rS 4<<21, rA 3<<16, rB 5<<11, XO 539<<1" },
	{ "srad %r3, %r4, %r5", 0x7C832E34U, 1, "srad: opcode 31<<26, rS 4<<21, rA 3<<16, rB 5<<11, XO 794<<1" },
	{ "srawi %r3, %r4, 3", 0x7C831E70U, 0, "srawi: opcode 31<<26, rS 4<<21, rA 3<<16, SH 3<<11, XO 824<<1" },
	{ "srawi %r3, %r4, 31", 0x7C83FE70U, 0, "srawi, the largest SH" },
	{ "sradi %r3, %r4, 3", 0x7C831E74U, 1, "sradi: XS form, XO 413<<2, SH 3 (sh5 0)" },
	{ "sradi %r3, %r4, 40", 0x7C834676U, 1, "sradi SH 40 = 0b101000: sh0:4 = 8 at bit 16, sh5 = 1 at bit 30" },
	{ "extsb %r3, %r4", 0x7C830774U, 0, "extsb: opcode 31<<26, rS 4<<21, rA 3<<16, XO 954<<1" },
	{ "extsb %r31, %r30", 0x7FDF0774U, 0, "extsb: opcode 31<<26, rS 30<<21, rA 31<<16, XO 954<<1" },
	{ "extsh %r3, %r4", 0x7C830734U, 0, "extsh: opcode 31<<26, rS 4<<21, rA 3<<16, XO 922<<1" },
	{ "extsh %r31, %r30", 0x7FDF0734U, 0, "extsh: opcode 31<<26, rS 30<<21, rA 31<<16, XO 922<<1" },
	{ "extsw %r3, %r4", 0x7C8307B4U, 1, "extsw: opcode 31<<26, rS 4<<21, rA 3<<16, XO 986<<1" },
	{ "extsw %r31, %r30", 0x7FDF07B4U, 1, "extsw: opcode 31<<26, rS 30<<21, rA 31<<16, XO 986<<1" },
	{ "lbz %r3, 8(%r4)", 0x88640008U, 0, "lbz: opcode 34<<26, rD 3<<21, rA 4<<16, d 8" },
	{ "lbz %r31, -4(%r1)", 0x8BE1FFFCU, 0, "lbz: opcode 34<<26, rD 31<<21, rA 1<<16, d -4" },
	{ "lbz %r0, 0(%r0)", 0x88000000U, 0, "lbz: opcode 34<<26, rD 0<<21, rA 0<<16, d 0" },
	{ "lhz %r3, 8(%r4)", 0xA0640008U, 0, "lhz: opcode 40<<26, rD 3<<21, rA 4<<16, d 8" },
	{ "lhz %r31, -4(%r1)", 0xA3E1FFFCU, 0, "lhz: opcode 40<<26, rD 31<<21, rA 1<<16, d -4" },
	{ "lhz %r0, 0(%r0)", 0xA0000000U, 0, "lhz: opcode 40<<26, rD 0<<21, rA 0<<16, d 0" },
	{ "lha %r3, 8(%r4)", 0xA8640008U, 0, "lha: opcode 42<<26, rD 3<<21, rA 4<<16, d 8" },
	{ "lha %r31, -4(%r1)", 0xABE1FFFCU, 0, "lha: opcode 42<<26, rD 31<<21, rA 1<<16, d -4" },
	{ "lha %r0, 0(%r0)", 0xA8000000U, 0, "lha: opcode 42<<26, rD 0<<21, rA 0<<16, d 0" },
	{ "lwz %r3, 8(%r4)", 0x80640008U, 0, "lwz: opcode 32<<26, rD 3<<21, rA 4<<16, d 8" },
	{ "lwz %r31, -4(%r1)", 0x83E1FFFCU, 0, "lwz: opcode 32<<26, rD 31<<21, rA 1<<16, d -4" },
	{ "lwz %r0, 0(%r0)", 0x80000000U, 0, "lwz: opcode 32<<26, rD 0<<21, rA 0<<16, d 0" },
	{ "stb %r3, 8(%r4)", 0x98640008U, 0, "stb: opcode 38<<26, rD 3<<21, rA 4<<16, d 8" },
	{ "stb %r31, -4(%r1)", 0x9BE1FFFCU, 0, "stb: opcode 38<<26, rD 31<<21, rA 1<<16, d -4" },
	{ "stb %r0, 0(%r0)", 0x98000000U, 0, "stb: opcode 38<<26, rD 0<<21, rA 0<<16, d 0" },
	{ "sth %r3, 8(%r4)", 0xB0640008U, 0, "sth: opcode 44<<26, rD 3<<21, rA 4<<16, d 8" },
	{ "sth %r31, -4(%r1)", 0xB3E1FFFCU, 0, "sth: opcode 44<<26, rD 31<<21, rA 1<<16, d -4" },
	{ "sth %r0, 0(%r0)", 0xB0000000U, 0, "sth: opcode 44<<26, rD 0<<21, rA 0<<16, d 0" },
	{ "stw %r3, 8(%r4)", 0x90640008U, 0, "stw: opcode 36<<26, rD 3<<21, rA 4<<16, d 8" },
	{ "stw %r31, -4(%r1)", 0x93E1FFFCU, 0, "stw: opcode 36<<26, rD 31<<21, rA 1<<16, d -4" },
	{ "stw %r0, 0(%r0)", 0x90000000U, 0, "stw: opcode 36<<26, rD 0<<21, rA 0<<16, d 0" },
	{ "stwu %r3, 8(%r4)", 0x94640008U, 0, "stwu: opcode 37<<26, rD 3<<21, rA 4<<16, d 8" },
	{ "stwu %r31, -4(%r1)", 0x97E1FFFCU, 0, "stwu: opcode 37<<26, rD 31<<21, rA 1<<16, d -4" },
	{ "lwz %r3, 32767(%r4)", 0x80647FFFU, 0, "lwz: opcode 32<<26, rD 3<<21, rA 4<<16, d 32767" },
	{ "lwz %r3, -32768(%r4)", 0x80648000U, 0, "lwz: opcode 32<<26, rD 3<<21, rA 4<<16, d -32768" },
	{ "lfs %f1, 16(%r3)", 0xC0230010U, 0, "lfs: opcode 48<<26, rD 1<<21, rA 3<<16, d 16" },
	{ "lfs %f31, -8(%r1)", 0xC3E1FFF8U, 0, "lfs: opcode 48<<26, rD 31<<21, rA 1<<16, d -8" },
	{ "lfd %f1, 16(%r3)", 0xC8230010U, 0, "lfd: opcode 50<<26, rD 1<<21, rA 3<<16, d 16" },
	{ "lfd %f31, -8(%r1)", 0xCBE1FFF8U, 0, "lfd: opcode 50<<26, rD 31<<21, rA 1<<16, d -8" },
	{ "stfs %f1, 16(%r3)", 0xD0230010U, 0, "stfs: opcode 52<<26, rD 1<<21, rA 3<<16, d 16" },
	{ "stfs %f31, -8(%r1)", 0xD3E1FFF8U, 0, "stfs: opcode 52<<26, rD 31<<21, rA 1<<16, d -8" },
	{ "stfd %f1, 16(%r3)", 0xD8230010U, 0, "stfd: opcode 54<<26, rD 1<<21, rA 3<<16, d 16" },
	{ "stfd %f31, -8(%r1)", 0xDBE1FFF8U, 0, "stfd: opcode 54<<26, rD 31<<21, rA 1<<16, d -8" },
	{ "ld %r3, 8(%r4)", 0xE8640008U, 1, "ld DS form: opcode 58<<26, rD 3<<21, rA 4<<16, ds 2, xo 0" },
	{ "ld %r31, -16(%r1)", 0xEBE1FFF0U, 1, "ld DS form: opcode 58<<26, rD 31<<21, rA 1<<16, ds -4, xo 0" },
	{ "ldu %r3, 8(%r4)", 0xE8640009U, 1, "ldu DS form: opcode 58<<26, rD 3<<21, rA 4<<16, ds 2, xo 1" },
	{ "ldu %r31, -16(%r1)", 0xEBE1FFF1U, 1, "ldu DS form: opcode 58<<26, rD 31<<21, rA 1<<16, ds -4, xo 1" },
	{ "lwa %r3, 8(%r4)", 0xE864000AU, 1, "lwa DS form: opcode 58<<26, rD 3<<21, rA 4<<16, ds 2, xo 2" },
	{ "lwa %r31, -16(%r1)", 0xEBE1FFF2U, 1, "lwa DS form: opcode 58<<26, rD 31<<21, rA 1<<16, ds -4, xo 2" },
	{ "std %r3, 8(%r4)", 0xF8640008U, 1, "std DS form: opcode 62<<26, rD 3<<21, rA 4<<16, ds 2, xo 0" },
	{ "std %r31, -16(%r1)", 0xFBE1FFF0U, 1, "std DS form: opcode 62<<26, rD 31<<21, rA 1<<16, ds -4, xo 0" },
	{ "stdu %r3, 8(%r4)", 0xF8640009U, 1, "stdu DS form: opcode 62<<26, rD 3<<21, rA 4<<16, ds 2, xo 1" },
	{ "stdu %r31, -16(%r1)", 0xFBE1FFF1U, 1, "stdu DS form: opcode 62<<26, rD 31<<21, rA 1<<16, ds -4, xo 1" },
	{ "ld %r3, 32764(%r4)", 0xE8647FFCU, 1, "ld DS form: opcode 58<<26, rD 3<<21, rA 4<<16, ds 8191, xo 0" },
	{ "std %r3, -32768(%r1)", 0xF8618000U, 1, "std DS form: opcode 62<<26, rD 3<<21, rA 1<<16, ds -8192, xo 0" },
	{ "lbzx %r3, %r4, %r5", 0x7C6428AEU, 0, "lbzx: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 87<<1, Rc 0" },
	{ "lbzx %r31, %r0, %r30", 0x7FE0F0AEU, 0, "lbzx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 87<<1, Rc 0" },
	{ "lhzx %r3, %r4, %r5", 0x7C642A2EU, 0, "lhzx: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 279<<1, Rc 0" },
	{ "lhzx %r31, %r0, %r30", 0x7FE0F22EU, 0, "lhzx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 279<<1, Rc 0" },
	{ "lhax %r3, %r4, %r5", 0x7C642AAEU, 0, "lhax: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 343<<1, Rc 0" },
	{ "lhax %r31, %r0, %r30", 0x7FE0F2AEU, 0, "lhax: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 343<<1, Rc 0" },
	{ "lwzx %r3, %r4, %r5", 0x7C64282EU, 0, "lwzx: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 23<<1, Rc 0" },
	{ "lwzx %r31, %r0, %r30", 0x7FE0F02EU, 0, "lwzx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 23<<1, Rc 0" },
	{ "stbx %r3, %r4, %r5", 0x7C6429AEU, 0, "stbx: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 215<<1, Rc 0" },
	{ "stbx %r31, %r0, %r30", 0x7FE0F1AEU, 0, "stbx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 215<<1, Rc 0" },
	{ "sthx %r3, %r4, %r5", 0x7C642B2EU, 0, "sthx: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 407<<1, Rc 0" },
	{ "sthx %r31, %r0, %r30", 0x7FE0F32EU, 0, "sthx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 407<<1, Rc 0" },
	{ "stwx %r3, %r4, %r5", 0x7C64292EU, 0, "stwx: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 151<<1, Rc 0" },
	{ "stwx %r31, %r0, %r30", 0x7FE0F12EU, 0, "stwx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 151<<1, Rc 0" },
	{ "lwarx %r3, %r4, %r5", 0x7C642828U, 0, "lwarx: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 20<<1, Rc 0" },
	{ "lwarx %r31, %r0, %r30", 0x7FE0F028U, 0, "lwarx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 20<<1, Rc 0" },
	{ "ldx %r3, %r4, %r5", 0x7C64282AU, 1, "ldx: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 21<<1, Rc 0" },
	{ "ldx %r31, %r0, %r30", 0x7FE0F02AU, 1, "ldx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 21<<1, Rc 0" },
	{ "stdx %r3, %r4, %r5", 0x7C64292AU, 1, "stdx: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 149<<1, Rc 0" },
	{ "stdx %r31, %r0, %r30", 0x7FE0F12AU, 1, "stdx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 149<<1, Rc 0" },
	{ "ldarx %r3, %r4, %r5", 0x7C6428A8U, 1, "ldarx: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 84<<1, Rc 0" },
	{ "ldarx %r31, %r0, %r30", 0x7FE0F0A8U, 1, "ldarx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 84<<1, Rc 0" },
	{ "stwcx. %r3, %r4, %r5", 0x7C64292DU, 0, "stwcx.: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 150<<1, Rc 1" },
	{ "stdcx. %r3, %r4, %r5", 0x7C6429ADU, 1, "stdcx.: opcode 31<<26, rD 3<<21, rA 4<<16, rB 5<<11, XO 214<<1, Rc 1" },
	{ "lfsx %f1, %r4, %r5", 0x7C242C2EU, 0, "lfsx: opcode 31<<26, rD 1<<21, rA 4<<16, rB 5<<11, XO 535<<1, Rc 0" },
	{ "lfsx %f31, %r0, %r30", 0x7FE0F42EU, 0, "lfsx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 535<<1, Rc 0" },
	{ "lfdx %f1, %r4, %r5", 0x7C242CAEU, 0, "lfdx: opcode 31<<26, rD 1<<21, rA 4<<16, rB 5<<11, XO 599<<1, Rc 0" },
	{ "lfdx %f31, %r0, %r30", 0x7FE0F4AEU, 0, "lfdx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 599<<1, Rc 0" },
	{ "stfsx %f1, %r4, %r5", 0x7C242D2EU, 0, "stfsx: opcode 31<<26, rD 1<<21, rA 4<<16, rB 5<<11, XO 663<<1, Rc 0" },
	{ "stfsx %f31, %r0, %r30", 0x7FE0F52EU, 0, "stfsx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 663<<1, Rc 0" },
	{ "stfdx %f1, %r4, %r5", 0x7C242DAEU, 0, "stfdx: opcode 31<<26, rD 1<<21, rA 4<<16, rB 5<<11, XO 727<<1, Rc 0" },
	{ "stfdx %f31, %r0, %r30", 0x7FE0F5AEU, 0, "stfdx: opcode 31<<26, rD 31<<21, rA 0<<16, rB 30<<11, XO 727<<1, Rc 0" },
	{ "mflr %r3", 0x7C6802A6U, 0, "mflr = mfspr: opcode 31<<26, rT 3<<21, spr 8 with halves swapped = 256 at bit 11, XO 339<<1" },
	{ "mtlr %r3", 0x7C6803A6U, 0, "mtlr = mtspr: opcode 31<<26, rT 3<<21, spr 8 with halves swapped = 256 at bit 11, XO 467<<1" },
	{ "mfctr %r3", 0x7C6902A6U, 0, "mfctr = mfspr: opcode 31<<26, rT 3<<21, spr 9 with halves swapped = 288 at bit 11, XO 339<<1" },
	{ "mtctr %r3", 0x7C6903A6U, 0, "mtctr = mtspr: opcode 31<<26, rT 3<<21, spr 9 with halves swapped = 288 at bit 11, XO 467<<1" },
	{ "mfxer %r3", 0x7C6102A6U, 0, "mfxer = mfspr: opcode 31<<26, rT 3<<21, spr 1 with halves swapped = 32 at bit 11, XO 339<<1" },
	{ "mtxer %r3", 0x7C6103A6U, 0, "mtxer = mtspr: opcode 31<<26, rT 3<<21, spr 1 with halves swapped = 32 at bit 11, XO 467<<1" },
	{ "mfspr %r0, 8", 0x7C0802A6U, 0, "mfspr 8: spr field (8&31)<<5 = 256 at bit 11" },
	{ "mtspr 9, %r31", 0x7FE903A6U, 0, "mtspr 9: spr field 288 at bit 11" },
	{ "mfspr %r3, 287", 0x7C7F42A6U, 0, "mfspr 287: low 5 bits 31, high 5 bits 8: field 31<<5|8 = 1000" },
	{ "mfcr %r3", 0x7C600026U, 0, "mfcr: opcode 31<<26, rD 3<<21, XO 19<<1" },
	{ "mtcrf 255, %r3", 0x7C6FF120U, 0, "mtcrf: opcode 31<<26, rS 3<<21, FXM 255<<12, XO 144<<1" },
	{ "mtcrf 128, %r4", 0x7C880120U, 0, "mtcrf FXM 128" },
	{ "sync", 0x7C0004ACU, 0, "sync: opcode 31<<26, XO 598<<1" },
	{ "sync 1", 0x7C2004ACU, 0, "sync with L 1 at bit 9..10" },
	{ "lwsync", 0x7C2004ACU, 1, "lwsync = sync 1" },
	{ "isync", 0x4C00012CU, 0, "isync: opcode 19<<26, XO 150<<1" },
	{ "sc", 0x44000002U, 0, "sc: opcode 17<<26, bit 30 set" },
	{ "tw 31, %r0, %r0", 0x7FE00008U, 0, "tw: opcode 31<<26, TO 31<<21, XO 4<<1" },
	{ "tw 4, %r3, %r4", 0x7C832008U, 0, "tw TO 4, rA 3, rB 4" },
	{ "twi 31, %r3, 0", 0x0FE30000U, 0, "twi: opcode 3<<26" },
	{ "rlwinm %r3, %r4, 2, 0, 29", 0x5483103AU, 0, "rlwinm: opcode 21<<26, rS 4<<21, rA 3<<16, SH 2<<11, MB 0<<6, ME 29<<1" },
	{ "rlwinm %r3, %r4, 0, 24, 31", 0x5483063EU, 0, "rlwinm: opcode 21<<26, rS 4<<21, rA 3<<16, SH 0<<11, MB 24<<6, ME 31<<1" },
	{ "rlwinm %r30, %r31, 31, 31, 31", 0x57FEFFFEU, 0, "rlwinm: opcode 21<<26, rS 31<<21, rA 30<<16, SH 31<<11, MB 31<<6, ME 31<<1" },
	{ "rlwimi %r3, %r4, 8, 16, 23", 0x5083442EU, 0, "rlwimi: opcode 20<<26, rS 4<<21, rA 3<<16, SH 8<<11, MB 16<<6, ME 23<<1" },
	{ "rlwimi %r6, %r5, 0, 0, 31", 0x50A6003EU, 0, "rlwimi: opcode 20<<26, rS 5<<21, rA 6<<16, SH 0<<11, MB 0<<6, ME 31<<1" },
	{ "rldicl %r3, %r4, 0, 32", 0x78830020U, 1, "rldicl: opcode 30<<26, rS 4<<21, rA 3<<16, sh0:4 0<<11, mb split 32, xo 0<<2, sh5 0<<1" },
	{ "rldicl %r3, %r4, 63, 1", 0x7883F842U, 1, "rldicl: opcode 30<<26, rS 4<<21, rA 3<<16, sh0:4 31<<11, mb split 1, xo 0<<2, sh5 1<<1" },
	{ "rldicl %r3, %r4, 33, 63", 0x78830FE2U, 1, "rldicl: opcode 30<<26, rS 4<<21, rA 3<<16, sh0:4 1<<11, mb split 63, xo 0<<2, sh5 1<<1" },
	{ "rldicr %r3, %r4, 5, 58", 0x78832EA4U, 1, "rldicr: opcode 30<<26, rS 4<<21, rA 3<<16, sh0:4 5<<11, mb split 58, xo 1<<2, sh5 0<<1" },
	{ "rldicr %r3, %r4, 0, 0", 0x78830004U, 1, "rldicr: opcode 30<<26, rS 4<<21, rA 3<<16, sh0:4 0<<11, mb split 0, xo 1<<2, sh5 0<<1" },
	{ "rldic %r3, %r4, 12, 40", 0x78836228U, 1, "rldic: opcode 30<<26, rS 4<<21, rA 3<<16, sh0:4 12<<11, mb split 40, xo 2<<2, sh5 0<<1" },
	{ "slwi %r3, %r4, 2", 0x5483103AU, 0, "slwi = rlwinm rA 3, rS 4, SH 2, MB 0, ME 29" },
	{ "slwi %r3, %r4, 31", 0x5483F800U, 0, "slwi = rlwinm rA 3, rS 4, SH 31, MB 0, ME 0" },
	{ "srwi %r3, %r4, 2", 0x5483F0BEU, 0, "srwi = rlwinm rA 3, rS 4, SH 30, MB 2, ME 31" },
	{ "srwi %r3, %r4, 31", 0x54830FFEU, 0, "srwi = rlwinm rA 3, rS 4, SH 1, MB 31, ME 31" },
	{ "clrlwi %r3, %r4, 16", 0x5483043EU, 0, "clrlwi = rlwinm rA 3, rS 4, SH 0, MB 16, ME 31" },
	{ "clrrwi %r1, %r1, 4", 0x54210036U, 0, "clrrwi = rlwinm rA 1, rS 1, SH 0, MB 0, ME 27" },
	{ "rotlwi %r3, %r4, 5", 0x5483283EU, 0, "rotlwi = rlwinm rA 3, rS 4, SH 5, MB 0, ME 31" },
	{ "extlwi %r3, %r4, 8, 4", 0x5483200EU, 0, "extlwi = rlwinm rA 3, rS 4, SH 4, MB 0, ME 7" },
	{ "sldi %r31, %r29, 3", 0x7BBF1F24U, 1, "sldi = rldicr: rS 29, rA 31, sh 3, m 60" },
	{ "sldi %r3, %r4, 63", 0x7883F806U, 1, "sldi = rldicr: rS 4, rA 3, sh 63, m 0" },
	{ "srdi %r3, %r4, 3", 0x7883E8C2U, 1, "srdi = rldicl: rS 4, rA 3, sh 61, m 3" },
	{ "srdi %r3, %r4, 63", 0x78830FE0U, 1, "srdi = rldicl: rS 4, rA 3, sh 1, m 63" },
	{ "clrldi %r3, %r4, 32", 0x78830020U, 1, "clrldi = rldicl: rS 4, rA 3, sh 0, m 32" },
	{ "clrrdi %r1, %r1, 4", 0x782106E4U, 1, "clrrdi = rldicr: rS 1, rA 1, sh 0, m 59" },
	{ "fadd %f1, %f2, %f3", 0xFC22182AU, 0, "fadd A form: opcode 63<<26, frD 1<<21, frA 2<<16, frB 3<<11, XO 21<<1" },
	{ "fadd %f31, %f30, %f29", 0xFFFEE82AU, 0, "fadd A form: opcode 63<<26, frD 31<<21, frA 30<<16, frB 29<<11, XO 21<<1" },
	{ "fsub %f1, %f2, %f3", 0xFC221828U, 0, "fsub A form: opcode 63<<26, frD 1<<21, frA 2<<16, frB 3<<11, XO 20<<1" },
	{ "fsub %f31, %f30, %f29", 0xFFFEE828U, 0, "fsub A form: opcode 63<<26, frD 31<<21, frA 30<<16, frB 29<<11, XO 20<<1" },
	{ "fdiv %f1, %f2, %f3", 0xFC221824U, 0, "fdiv A form: opcode 63<<26, frD 1<<21, frA 2<<16, frB 3<<11, XO 18<<1" },
	{ "fdiv %f31, %f30, %f29", 0xFFFEE824U, 0, "fdiv A form: opcode 63<<26, frD 31<<21, frA 30<<16, frB 29<<11, XO 18<<1" },
	{ "fadds %f1, %f2, %f3", 0xEC22182AU, 0, "fadds A form: opcode 59<<26, frD 1<<21, frA 2<<16, frB 3<<11, XO 21<<1" },
	{ "fadds %f31, %f30, %f29", 0xEFFEE82AU, 0, "fadds A form: opcode 59<<26, frD 31<<21, frA 30<<16, frB 29<<11, XO 21<<1" },
	{ "fsubs %f1, %f2, %f3", 0xEC221828U, 0, "fsubs A form: opcode 59<<26, frD 1<<21, frA 2<<16, frB 3<<11, XO 20<<1" },
	{ "fsubs %f31, %f30, %f29", 0xEFFEE828U, 0, "fsubs A form: opcode 59<<26, frD 31<<21, frA 30<<16, frB 29<<11, XO 20<<1" },
	{ "fdivs %f1, %f2, %f3", 0xEC221824U, 0, "fdivs A form: opcode 59<<26, frD 1<<21, frA 2<<16, frB 3<<11, XO 18<<1" },
	{ "fdivs %f31, %f30, %f29", 0xEFFEE824U, 0, "fdivs A form: opcode 59<<26, frD 31<<21, frA 30<<16, frB 29<<11, XO 18<<1" },
	{ "fmul %f1, %f2, %f3", 0xFC2200F2U, 0, "fmul A form: opcode 63<<26, frD 1<<21, frA 2<<16, frC 3<<6, XO 25<<1" },
	{ "fmul %f31, %f30, %f29", 0xFFFE0772U, 0, "fmul A form: opcode 63<<26, frD 31<<21, frA 30<<16, frC 29<<6, XO 25<<1" },
	{ "fmuls %f1, %f2, %f3", 0xEC2200F2U, 0, "fmuls A form: opcode 59<<26, frD 1<<21, frA 2<<16, frC 3<<6, XO 25<<1" },
	{ "fmuls %f31, %f30, %f29", 0xEFFE0772U, 0, "fmuls A form: opcode 59<<26, frD 31<<21, frA 30<<16, frC 29<<6, XO 25<<1" },
	{ "fmadd %f1, %f2, %f3, %f4", 0xFC2220FAU, 0, "fmadd: frD 1, frA 2, frC 3, frB 4, XO 29<<1" },
	{ "fmsub %f1, %f2, %f3, %f4", 0xFC2220F8U, 0, "fmsub: XO 28<<1" },
	{ "fneg %f1, %f2", 0xFC201050U, 0, "fneg X form: opcode 63<<26, frD 1<<21, frB 2<<11, XO 40<<1" },
	{ "fneg %f31, %f30", 0xFFE0F050U, 0, "fneg X form: opcode 63<<26, frD 31<<21, frB 30<<11, XO 40<<1" },
	{ "fabs %f1, %f2", 0xFC201210U, 0, "fabs X form: opcode 63<<26, frD 1<<21, frB 2<<11, XO 264<<1" },
	{ "fabs %f31, %f30", 0xFFE0F210U, 0, "fabs X form: opcode 63<<26, frD 31<<21, frB 30<<11, XO 264<<1" },
	{ "fmr %f1, %f2", 0xFC201090U, 0, "fmr X form: opcode 63<<26, frD 1<<21, frB 2<<11, XO 72<<1" },
	{ "fmr %f31, %f30", 0xFFE0F090U, 0, "fmr X form: opcode 63<<26, frD 31<<21, frB 30<<11, XO 72<<1" },
	{ "frsp %f1, %f2", 0xFC201018U, 0, "frsp X form: opcode 63<<26, frD 1<<21, frB 2<<11, XO 12<<1" },
	{ "frsp %f31, %f30", 0xFFE0F018U, 0, "frsp X form: opcode 63<<26, frD 31<<21, frB 30<<11, XO 12<<1" },
	{ "fctiwz %f1, %f2", 0xFC20101EU, 0, "fctiwz X form: opcode 63<<26, frD 1<<21, frB 2<<11, XO 15<<1" },
	{ "fctiwz %f31, %f30", 0xFFE0F01EU, 0, "fctiwz X form: opcode 63<<26, frD 31<<21, frB 30<<11, XO 15<<1" },
	{ "fctidz %f1, %f2", 0xFC20165EU, 1, "fctidz X form: opcode 63<<26, frD 1<<21, frB 2<<11, XO 815<<1" },
	{ "fctidz %f31, %f30", 0xFFE0F65EU, 1, "fctidz X form: opcode 63<<26, frD 31<<21, frB 30<<11, XO 815<<1" },
	{ "fcfid %f1, %f2", 0xFC20169CU, 1, "fcfid X form: opcode 63<<26, frD 1<<21, frB 2<<11, XO 846<<1" },
	{ "fcfid %f31, %f30", 0xFFE0F69CU, 1, "fcfid X form: opcode 63<<26, frD 31<<21, frB 30<<11, XO 846<<1" },
	{ "fcmpu %cr0, %f1, %f2", 0xFC011000U, 0, "fcmpu: opcode 63<<26, crfD 0, frA 1, frB 2, XO 0" },
	{ "fcmpu %cr1, %f3, %f4", 0xFC832000U, 0, "fcmpu crfD 1 at bit 6 = 4<<21" },
	{ "fcmpo %cr7, %f3, %f4", 0xFF832040U, 0, "fcmpo: XO 32<<1, crfD 7" },
	{ "mffs %f1", 0xFC20048EU, 0, "mffs: opcode 63<<26, XO 583<<1" },
	{ "mtfsf 255, %f1", 0xFDFE0D8EU, 0, "mtfsf: FM 255<<17, frB 1, XO 711<<1" },
	{ "creqv 6, 6, 6", 0x4CC63242U, 0, "creqv: opcode 19<<26, crbD 6, crbA 6, crbB 6, XO 289<<1" },
	{ "creqv 1, 2, 3", 0x4C221A42U, 0, "creqv crbD 1, crbA 2, crbB 3" },
	{ "crxor 6, 6, 6", 0x4CC63182U, 0, "crxor: opcode 19<<26, crbD 6, crbA 6, crbB 6, XO 193<<1" },
	{ "crxor 1, 2, 3", 0x4C221982U, 0, "crxor crbD 1, crbA 2, crbB 3" },
	{ "crnor 6, 6, 6", 0x4CC63042U, 0, "crnor: opcode 19<<26, crbD 6, crbA 6, crbB 6, XO 33<<1" },
	{ "crnor 1, 2, 3", 0x4C221842U, 0, "crnor crbD 1, crbA 2, crbB 3" },
	{ "cror 6, 6, 6", 0x4CC63382U, 0, "cror: opcode 19<<26, crbD 6, crbA 6, crbB 6, XO 449<<1" },
	{ "cror 1, 2, 3", 0x4C221B82U, 0, "cror crbD 1, crbA 2, crbB 3" },
	{ "crset 6", 0x4CC63242U, 0, "crset = creqv bx,bx,bx" },
	{ "crclr 6", 0x4CC63182U, 0, "crclr = crxor bx,bx,bx" },
	{ "crset 31", 0x4FFFFA42U, 0, "crset 31" },
	{ "blr", 0x4E800020U, 0, "blr = bclr 20,0" },
	{ "bctr", 0x4E800420U, 0, "bctr = bcctr 20,0" },
	{ "bctrl", 0x4E800421U, 0, "bctrl = bcctrl 20,0" },
	{ "blrl", 0x4E800021U, 0, "blrl = bclrl 20,0" },
	{ "bclr 12, 2", 0x4D820020U, 0, "bclr: opcode 19<<26, BO 12, BI 2, XO 16<<1" },
	{ "bcctr 4, 6", 0x4C860420U, 0, "bcctr: XO 528<<1, BO 4, BI 6" },
	{ "bcctrl 20, 0", 0x4E800421U, 0, "bcctrl: LK 1" },
	{ "bclrl 16, 0", 0x4E000021U, 0, "bclrl: BO 16 (decrement), LK 1" },
	{ "bltlr", 0x4D800020U, 0, "bltlr = bclr 12,0" },
	{ "bltlr %cr2", 0x4D880020U, 0, "bltlr cr2 = bclr 12,8" },
	{ "bgtlr", 0x4D810020U, 0, "bgtlr = bclr 12,1" },
	{ "bgtlr %cr2", 0x4D890020U, 0, "bgtlr cr2 = bclr 12,9" },
	{ "beqlr", 0x4D820020U, 0, "beqlr = bclr 12,2" },
	{ "beqlr %cr2", 0x4D8A0020U, 0, "beqlr cr2 = bclr 12,10" },
	{ "bunlr", 0x4D830020U, 0, "bunlr = bclr 12,3" },
	{ "bunlr %cr2", 0x4D8B0020U, 0, "bunlr cr2 = bclr 12,11" },
	{ "bgelr", 0x4C800020U, 0, "bgelr = bclr 4,0" },
	{ "bgelr %cr2", 0x4C880020U, 0, "bgelr cr2 = bclr 4,8" },
	{ "blelr", 0x4C810020U, 0, "blelr = bclr 4,1" },
	{ "blelr %cr2", 0x4C890020U, 0, "blelr cr2 = bclr 4,9" },
	{ "bnelr", 0x4C820020U, 0, "bnelr = bclr 4,2" },
	{ "bnelr %cr2", 0x4C8A0020U, 0, "bnelr cr2 = bclr 4,10" },
	{ "bnulr", 0x4C830020U, 0, "bnulr = bclr 4,3" },
	{ "bnulr %cr2", 0x4C8B0020U, 0, "bnulr cr2 = bclr 4,11" },
	{ "bsolr", 0x4D830020U, 0, "bsolr = bunlr" },
	{ "add. %r3, %r4, %r5", 0x7C642A15U, 0, "add. = add with Rc 1" },
	{ "or. %r3, %r4, %r5", 0x7C832B79U, 0, "or. = or with Rc 1" },
	{ "mr. %r3, %r4", 0x7C832379U, 0, "mr. = or. rA,rS,rS" },
	{ "slwi. %r3, %r4, 2", 0x5483103BU, 0, "slwi. = rlwinm. rA,rS,2,0,29" },
	{ "rlwinm. %r3, %r4, 0, 31, 31", 0x548307FFU, 0, "rlwinm. = rlwinm with Rc 1" },
	{ "neg. %r3, %r4", 0x7C6400D1U, 0, "neg. = neg with Rc 1" },
	{ "fmr. %f1, %f2", 0xFC201091U, 0, "fmr. = fmr with Rc 1" },
	{ "fadd. %f1, %f2, %f3", 0xFC22182BU, 0, "fadd. = fadd with Rc 1" },
	{ "extsw. %r3, %r4", 0x7C8307B5U, 1, "extsw. = extsw with Rc 1" },
	{ "rldicl. %r3, %r4, 0, 32", 0x78830021U, 1, "rldicl. = rldicl with Rc 1" },
	{ "mulli %r3, %r4, 100", 0x1C640064U, 0, "mulli: opcode 7<<26, rD 3<<21, rA 4<<16, SI 100 (an even immediate)" },
	{ "andi. %r3, %r4, 100", 0x70830064U, 0, "andi.: opcode 28<<26, rS 4<<21, rA 3<<16, UI 100" },
	{ "cmplwi %r3, 100", 0x28030064U, 0, "cmplwi = cmpli crf 0, L 0: opcode 10<<26, rA 3<<16, UI 100" },
	{ "cmpldi %r3, 100", 0x28230064U, 1, "cmpldi = cmpli crf 0, L 1" },
	{ "blt %cr1, 1f\n1:", 0x41840004U, 0, "blt cr1: bc 12, BI 4*1+0 = 4, BD 4" },
	{ "ble %cr1, 1f\n1:", 0x40850004U, 0, "ble cr1: bc 4, BI 4*1+1 = 5, BD 4" },
	{ "bge %cr1, 1f\n1:", 0x40840004U, 0, "bge cr1: bc 4, BI 4, BD 4" },
	{ "bun %cr1, 1f\n1:", 0x41870004U, 0, "bun cr1: bc 12, BI 7, BD 4" },
	{ "bnu %cr1, 1f\n1:", 0x40870004U, 0, "bnu cr1: bc 4, BI 7, BD 4" },
	{ "lwz %r3, 0(%r31)", 0x807F0000U, 0, "lwz: rA 31 is the largest base register" },
	{ "ld %r3, 0(%r31)", 0xE87F0000U, 1, "ld: rA 31" },
	{ "bso %cr1, 1f\n1:", 0x41870004U, 0, "bso cr1 is bun cr1: bc 12, BI 7" },
	{ "bns %cr1, 1f\n1:", 0x40870004U, 0, "bns cr1 is bnu cr1: bc 4, BI 7" },
	{ "bsolr %cr1", 0x4D870020U, 0, "bsolr cr1 is bunlr cr1: bclr 12, BI 7" },
	{ "bnslr %cr1", 0x4C870020U, 0, "bnslr cr1 is bnulr cr1: bclr 4, BI 7" },
	{ "lwz %r3, 0(31)", 0x807F0000U, 0, "the base register written as a number: 31" },
	{ "cmplwi %cr2, %r3, 100", 0x29030064U, 0, "cmplwi crf 2: crfD 2<<23 = 0x1000000" },
	{ "cmpldi %cr2, %r3, 100", 0x29230064U, 1, "cmpldi crf 2, L 1" },
	{ "lwa %r3, 8(%r4)", 0xE864000AU, 1, "lwa: opcode 58<<26, rD 3<<21, rA 4<<16, ds 8, xo 2" },
	{ "ldu %r3, 8(%r4)", 0xE8640009U, 1, "ldu: opcode 58<<26, ds 8, xo 1" },
};

/*
 * Statements that need a label or an absolute target, and the words they assemble to.
 *
 * A relative target is the distance from the branch word: the label of "1f"
 * four bytes on is +8 from a branch followed by one word.  The LI field is
 * bits 6..29 of b and bl, the BD field is bits 16..29 of the bc forms.
 */
static const struct ppc_text_vector ppc_text_vectors[] = {
	{ "b 1f\nnop\n1: nop", "48000008 60000000 60000000", 0, "b: opcode 18<<26, LI = +8" },
	{ "1: nop\nb 1b", "60000000 4BFFFFFC", 0, "b backward: LI = -4 = 0x3FFFFFC" },
	{ "bl 1f\nnop\n1: nop", "48000009 60000000 60000000", 0, "bl: LK bit 1" },
	{ "b 2f\n1: b 1b\n2: nop", "48000008 48000000 60000000", 0, "b to the next instruction but one; b to itself is 0" },
	{ "beq 1f\nnop\n1: nop", "41820008 60000000 60000000", 0, "beq = bc 12,2: 16<<26 | 12<<21 | 2<<16 | BD 8" },
	{ "bne 1f\nnop\n1: nop", "40820008 60000000 60000000", 0, "bne = bc 4,2" },
	{ "blt 1f\nnop\n1: nop", "41800008 60000000 60000000", 0, "blt = bc 12,0" },
	{ "bgt 1f\nnop\n1: nop", "41810008 60000000 60000000", 0, "bgt = bc 12,1" },
	{ "ble 1f\nnop\n1: nop", "40810008 60000000 60000000", 0, "ble = bc 4,1" },
	{ "bge 1f\nnop\n1: nop", "40800008 60000000 60000000", 0, "bge = bc 4,0" },
	{ "bun 1f\nnop\n1: nop", "41830008 60000000 60000000", 0, "bun = bc 12,3" },
	{ "bnu 1f\nnop\n1: nop", "40830008 60000000 60000000", 0, "bnu = bc 4,3" },
	{ "bso 1f\nnop\n1: nop", "41830008 60000000 60000000", 0, "bso is another spelling of bun" },
	{ "bns 1f\nnop\n1: nop", "40830008 60000000 60000000", 0, "bns is another spelling of bnu" },
	{ "beq %cr1, 1f\nnop\n1: nop", "41860008 60000000 60000000", 0, "BI = 4*1 + 2 = 6" },
	{ "bne cr2, 1f\nnop\n1: nop", "408A0008 60000000 60000000", 0, "BI = 4*2 + 2 = 10; cr2 without the percent sign" },
	{ "bgt %cr7, 1f\nnop\n1: nop", "419D0008 60000000 60000000", 0, "BI = 4*7 + 1 = 29" },
	{ "1: nop\nbne 1b", "60000000 4082FFFC", 0, "bne backward: BD = -4 = 0xFFFC" },
	{ "bc 16, 0, 1f\nnop\n1: nop", "42000008 60000000 60000000", 0, "bc 16,0: opcode 16<<26 | BO 16<<21" },
	{ "bc 12, 2, 1f\nnop\n1: nop", "41820008 60000000 60000000", 0, "bc 12,2 is beq" },
	{ "bcl 20, 31, 1f\n1: mflr %r2", "429F0005 7C4802A6", 0, "bcl 20,31: BO 20<<21, BI 31<<16, LK; BD +4; then mflr r2" },
	{ "bcl 20, 31, .+4", "429F0005", 0, "the dot is the place of the instruction: +4" },
	{ "b .+8\nnop\nnop", "48000008 60000000 60000000", 0, "b .+8" },
	{ "bne .-0", "40820000", 0, "bne to itself" },
	{ "ba 256", "48000102", 0, "ba: AA bit 1 and LI = 256" },
	{ "bla 256", "48000103", 0, "bla: AA and LK" },
	{ "ba -4", "4BFFFFFE", 0, "ba with the address -4: 0x3FFFFFC | AA" },
	{ "bca 12, 2, 8", "4182000A", 0, "bca: BD 8 | AA" },
	{ "bcla 12, 2, 8", "4182000B", 0, "bcla: AA and LK" },
	{ "bc 12, 2, 2f\nnop\n2: bc 4, 2, 1f\n1: nop", "41820008 60000000 40820004 60000000", 0, "two conditional branches, forward" },
	{ "stwu %r1, -16(%r1)\nmflr %r0\nstw %r0, 20(%r1)\nlwz %r0, 20(%r1)\nmtlr %r0\naddi %r1, %r1, 16\nblr", "9421FFF0 7C0802A6 90010014 80010014 7C0803A6 38210010 4E800020", 0, "a function frame: stwu 37, mflr, stw 36, lwz 32, mtlr, addi 14, blr" },
	{ "std %r0, 16(%r1)\nstdu %r1, -32(%r1)\nld %r0, 16(%r1)", "F8010010 F821FFE1 E8010010", 1, "std 62 xo 0, stdu 62 xo 1 (disp -32 = 0xFFE0 | 1), ld 58 xo 0" },
	{ "lis %r3, 4660\nori %r3, %r3, 22136", "3C601234 60635678", 0, "lis = addis rD,0,0x1234; ori 24<<26 rS=3 rA=3 UI=0x5678" },
	{ "li %r0, 1\nsc", "38000001 44000002", 0, "li = addi rD,0,1; sc" },
	{ "ba -33554432", "4A000002", 0, "ba at the lowest address: LI = 0x2000000" },
	{ "ba 33554428", "49FFFFFE", 0, "ba at the highest address: LI = 0x1FFFFFC" },
	{ "bca 12, 2, -32768", "41828002", 0, "bca at BD -32768 = 0x8000" },
	{ "bca 12, 2, 32764", "41827FFE", 0, "bca at BD 32764 = 0x7FFC" },
};

/*
 * One relocation per row, with the word the field is left zero in.
 *
 * A symbol that is never defined stays a relocation against its name.  A
 * 16-bit field is the half of the word at offset 2, a branch field the whole
 * word at offset 0.  The type numbers are those of the PowerPC (32-bit) and
 * 64-bit PowerPC ELF relocation tables.
 */
static const struct ppc_reloc_vector ppc_reloc_vectors[] = {
	/* The half-word relocations of a D-form field, without and with the half modifiers. */
	{ "addi %r3, %r4, foo", 1, "38640000", 3, 2, 0, "R_PPC64_ADDR16 at the low halfword" },
	{ "addi %r3, %r4, foo", 0, "38640000", 3, 2, 0, "R_PPC_ADDR16 at the low halfword" },
	{ "addi %r3, %r4, foo@l", 1, "38640000", 4, 2, 0, "ADDR16_LO" },
	{ "addi %r3, %r4, foo@l", 0, "38640000", 4, 2, 0, "ADDR16_LO" },
	{ "addis %r3, %r4, foo@h", 1, "3C640000", 5, 2, 0, "ADDR16_HI" },
	{ "addis %r3, %r4, foo@h", 0, "3C640000", 5, 2, 0, "ADDR16_HI" },
	{ "addis %r3, %r4, foo@ha", 1, "3C640000", 6, 2, 0, "ADDR16_HA" },
	{ "addis %r3, %r4, foo@ha", 0, "3C640000", 6, 2, 0, "ADDR16_HA" },
	{ "lis %r3, foo@ha", 0, "3C600000", 6, 2, 0, "lis = addis with rA 0" },
	{ "li %r3, foo", 0, "38600000", 3, 2, 0, "li with a symbol" },
	{ "ori %r3, %r3, foo@l", 0, "60630000", 4, 2, 0, "ori UI field" },
	{ "lis %r3, foo@higher", 1, "3C600000", 39, 2, 0, "ADDR16_HIGHER" },
	{ "ori %r3, %r3, foo@highera", 1, "60630000", 40, 2, 0, "ADDR16_HIGHERA" },
	{ "lis %r3, foo@highest", 1, "3C600000", 41, 2, 0, "ADDR16_HIGHEST" },
	{ "ori %r3, %r3, foo@highesta", 1, "60630000", 42, 2, 0, "ADDR16_HIGHESTA" },
	{ "addi %r3, %r4, foo+8", 1, "38640000", 3, 2, 8, "the constant part is the addend" },
	{ "addis %r3, %r4, (foo+16)@ha", 1, "3C640000", 6, 2, 16, "a modifier after parentheses applies to the whole expression" },
	{ "addis %r3, %r4, foo+16@ha", 0, "3C640000", 6, 2, 16, "and so does one after a sum" },
	{ "addi %r3, %r4, foo-4@l", 0, "38640000", 4, 2, -4, "a negative addend" },
	/* GOT and TOC offsets. */
	{ "addi %r3, %r4, foo@got", 1, "38640000", 14, 2, 0, "GOT16" },
	{ "addi %r3, %r4, foo@got", 0, "38640000", 14, 2, 0, "GOT16" },
	{ "addi %r3, %r4, foo@got@l", 1, "38640000", 15, 2, 0, "GOT16_LO" },
	{ "addi %r3, %r4, foo@got@l", 0, "38640000", 15, 2, 0, "GOT16_LO" },
	{ "addis %r3, %r4, foo@got@h", 1, "3C640000", 16, 2, 0, "GOT16_HI" },
	{ "addis %r3, %r4, foo@got@h", 0, "3C640000", 16, 2, 0, "GOT16_HI" },
	{ "addis %r3, %r4, foo@got@ha", 1, "3C640000", 17, 2, 0, "GOT16_HA" },
	{ "addis %r3, %r4, foo@got@ha", 0, "3C640000", 17, 2, 0, "GOT16_HA" },
	{ "lwz %r3, foo@got(%r30)", 0, "807E0000", 14, 2, 0, "lwz 32<<26 | rD 3<<21 | rA 30<<16, GOT16" },
	{ "addi %r3, %r4, foo@toc", 1, "38640000", 47, 2, 0, "TOC16" },
	{ "addi %r3, %r3, foo@toc@l", 1, "38630000", 48, 2, 0, "TOC16_LO" },
	{ "addis %r3, %r2, foo@toc@h", 1, "3C620000", 49, 2, 0, "TOC16_HI" },
	{ "addis %r3, %r2, foo@toc@ha", 1, "3C620000", 50, 2, 0, "TOC16_HA" },
	{ "lwz %r3, foo@toc@l(%r3)", 1, "80630000", 48, 2, 0, "a D-form load through the TOC" },
	/* The DS forms have types of their own for the ones that fit. */
	{ "ld %r3, foo(%r4)", 1, "E8640000", 56, 2, 0, "ADDR16_DS" },
	{ "ld %r3, foo@l(%r4)", 1, "E8640000", 57, 2, 0, "ADDR16_LO_DS" },
	{ "ld %r3, foo@got(%r2)", 1, "E8620000", 58, 2, 0, "GOT16_DS" },
	{ "ld %r3, foo@got@l(%r3)", 1, "E8630000", 59, 2, 0, "GOT16_LO_DS" },
	{ "ld %r3, foo@toc(%r2)", 1, "E8620000", 63, 2, 0, "TOC16_DS" },
	{ "ld %r3, foo@toc@l(%r3)", 1, "E8630000", 64, 2, 0, "TOC16_LO_DS" },
	/* Branch fields: the whole word is the field, relative to the place, or absolute. */
	{ "bl foo", 1, "48000001", 10, 0, 0, "REL24" },
	{ "bl foo", 0, "48000001", 10, 0, 0, "REL24" },
	{ "b foo", 0, "48000000", 10, 0, 0, "REL24" },
	{ "bl foo+8", 0, "48000001", 10, 0, 8, "REL24 with an addend" },
	{ "bl foo@plt", 0, "48000001", 18, 0, 0, "PLTREL24 in the 32-bit mode" },
	{ "bl foo@plt", 1, "48000001", 10, 0, 0, "the 64-bit mode calls through the PLT with REL24" },
	{ "beq foo", 1, "41820000", 11, 0, 0, "REL14" },
	{ "bne foo", 0, "40820000", 11, 0, 0, "REL14" },
	{ "bc 12, 2, foo", 0, "41820000", 11, 0, 0, "REL14" },
	{ "ba foo", 0, "48000002", 2, 0, 0, "ADDR24" },
	{ "bca 12, 2, foo", 1, "41820002", 7, 0, 0, "ADDR14" },
	{ "nop\nnop\nbl foo", 1, "60000000 60000000 48000001", 10, 8, 0, "the offset of the field is that of the instruction" },
	/* The thread-local halves, 64-bit mode: r13 is the thread pointer; the types are those of the 64-bit ELF table. */
	{ "addis %r3, %r13, foo@tprel@ha", 1, "3C6D0000", 72, 2, 0, "addis 15<<26 | rD 3<<21 | rA 13<<16; TPREL16_HA" },
	{ "addi %r3, %r3, foo@tprel@l", 1, "38630000", 70, 2, 0, "addi 14<<26 | rD 3<<21 | rA 3<<16; TPREL16_LO (D form)" },
	{ "addis %r3, %r13, foo@tprel@h", 1, "3C6D0000", 71, 2, 0, "TPREL16_HI" },
	{ "addi %r3, %r13, foo@tprel", 1, "386D0000", 69, 2, 0, "TPREL16" },
	{ "lwz %r3, foo@tprel@l(%r3)", 1, "80630000", 70, 2, 0, "a D-form load keeps TPREL16_LO" },
	{ "ld %r3, foo@tprel@l(%r3)", 1, "E8630000", 96, 2, 0, "ld 58<<26 | rD 3<<21 | rA 3<<16; a DS-form load takes TPREL16_LO_DS" },
	{ "ld %r3, foo@tprel(%r13)", 1, "E86D0000", 95, 2, 0, "a DS-form load takes TPREL16_DS" },
	{ "addis %r9, %r2, foo@got@tprel@ha", 1, "3D220000", 90, 2, 0, "rD 9<<21 | rA 2<<16; GOT_TPREL16_HA" },
	{ "ld %r9, foo@got@tprel@l(%r9)", 1, "E9290000", 88, 2, 0, "ld rD 9<<21 | rA 9<<16; GOT_TPREL16_LO_DS (the DS form of _LO)" },
	{ "ld %r9, foo@got@tprel(%r2)", 1, "E9220000", 87, 2, 0, "GOT_TPREL16_DS" },
	{ "addis %r3, %r2, foo@got@tlsgd@ha", 1, "3C620000", 82, 2, 0, "GOT_TLSGD16_HA" },
	{ "addi %r3, %r3, foo@got@tlsgd@l", 1, "38630000", 80, 2, 0, "GOT_TLSGD16_LO" },
	{ "addi %r3, %r2, foo@got@tlsgd", 1, "38620000", 79, 2, 0, "GOT_TLSGD16" },
	{ "add %r9, %r9, foo@tls", 1, "7D296A14", 67, 0, 0, "add 31<<26 | rD 9<<21 | rA 9<<16 | rB 13<<11 | xo 266<<1; TLS marks the instruction" },
	{ "lwzx %r0, %r9, foo@tls", 1, "7C09682E", 67, 0, 0, "lwzx xo 23<<1 with rB 13; TLS" },
	/* The same in the 32-bit mode: r2 is the thread pointer; the types are those of the 32-bit ELF table. */
	{ "addis %r3, %r2, foo@tprel@ha", 0, "3C620000", 72, 2, 0, "TPREL16_HA" },
	{ "addi %r3, %r3, foo@tprel@l", 0, "38630000", 70, 2, 0, "TPREL16_LO" },
	{ "addis %r3, %r2, foo@tprel@h", 0, "3C620000", 71, 2, 0, "TPREL16_HI" },
	{ "addi %r3, %r2, foo@tprel", 0, "38620000", 69, 2, 0, "TPREL16" },
	{ "lwz %r9, foo@got@tprel(%r30)", 0, "813E0000", 87, 2, 0, "lwz 32<<26 | rD 9<<21 | rA 30<<16; GOT_TPREL16" },
	{ "lwz %r9, foo@got@tprel@l(%r9)", 0, "81290000", 88, 2, 0, "GOT_TPREL16_LO" },
	{ "addis %r9, %r30, foo@got@tprel@ha", 0, "3D3E0000", 90, 2, 0, "GOT_TPREL16_HA" },
	{ "addi %r3, %r30, foo@got@tlsgd", 0, "387E0000", 79, 2, 0, "GOT_TLSGD16" },
	{ "addis %r3, %r30, foo@got@tlsgd@ha", 0, "3C7E0000", 82, 2, 0, "GOT_TLSGD16_HA" },
	{ "addi %r3, %r3, foo@got@tlsgd@l", 0, "38630000", 80, 2, 0, "GOT_TLSGD16_LO" },
	{ "add %r9, %r9, foo@tls", 0, "7D291214", 67, 0, 0, "rB 2<<11; R_PPC_TLS" },
	{ "lwzx %r0, %r9, foo@tls", 0, "7C09102E", 67, 0, 0, "lwzx with rB 2" },
	{ "nop\naddi %r3, %r4, foo@l", 0, "60000000 38640000", 4, 6, 0, "the halfword of the second word is at offset 6" },
};

/*
 * The fixup writer's cases: relocation type, field size, whether it is PC-relative, the value, and the bytes before and after.
 *
 * The ranges are those of the fields: a branch distance is a multiple of 4
 * within -2^25..2^25-4 (b) or -2^15..2^15-4 (bc); a halfword takes
 * -32768..65535; the DS forms keep the two low bits of the halfword.  The
 * adjusted halves are the #lo, #hi, #ha, #higher, #highera, #highest and
 * #highesta of the relocation notation.
 */
static const struct fixup_case fixup_cases[] = {
	/* b and bl: the LI field is bits 6..29, the opcode and the AA and LK bits stay. */
	{ ZC_R_PPC_REL24, 4, 1, 8, "48000001", 0, "48000009" },
	{ ZC_R_PPC_REL24, 4, 1, -4, "48000000", 0, "4BFFFFFC" },
	{ ZC_R_PPC_REL24, 4, 1, 33554428, "48000000", 0, "49FFFFFC" },
	{ ZC_R_PPC_REL24, 4, 1, 33554432, "48000000", -1, "" },
	{ ZC_R_PPC_REL24, 4, 1, -33554432, "48000000", 0, "4A000000" },
	{ ZC_R_PPC_REL24, 4, 1, -33554436, "48000000", -1, "" },
	{ ZC_R_PPC_REL24, 4, 1, 6, "48000000", -1, "" },
	{ ZC_R_PPC_REL24, 4, 1, 0, "4BFFFFFD", 0, "48000001" },
	{ ZC_R_PPC_REL24, 2, 1, 8, "48000000", -1, "" },
	{ ZC_R_PPC_ADDR24, 4, 0, 256, "48000002", 0, "48000102" },
	{ ZC_R_PPC_PLTREL24, 4, 1, 8, "48000001", 1, "" },
	/* bc and its variants: the BD field is bits 16..29. */
	{ ZC_R_PPC_REL14, 4, 1, 32764, "40820000", 0, "40827FFC" },
	{ ZC_R_PPC_REL14, 4, 1, 32768, "40820000", -1, "" },
	{ ZC_R_PPC_REL14, 4, 1, -32768, "40820000", 0, "40828000" },
	{ ZC_R_PPC_REL14, 4, 1, -32772, "40820000", -1, "" },
	{ ZC_R_PPC_ADDR14, 4, 0, -32768, "4182000A", 0, "41828002" },
	{ ZC_R_PPC_ADDR14, 4, 0, 32764, "4182000A", 0, "41827FFE" },
	{ ZC_R_PPC_REL14, 4, 1, 2, "40820000", -1, "" },
	{ ZC_R_PPC_REL14, 4, 1, -4, "41860001", 0, "4186FFFD" },
	{ ZC_R_PPC_ADDR14, 4, 0, 8, "4182000A", 0, "4182000A" },
	/* Halfwords: the types that take the whole value, and the ones that cut it to a half first. */
	{ ZC_R_PPC_ADDR16, 2, 0, 65535, "AAAA", 0, "FFFF" },
	{ ZC_R_PPC_ADDR16, 2, 0, -32768, "AAAA", 0, "8000" },
	{ ZC_R_PPC_ADDR16, 2, 0, 65536, "AAAA", -1, "" },
	{ ZC_R_PPC_ADDR16, 2, 0, -32769, "AAAA", -1, "" },
	{ ZC_R_PPC_ADDR16, 4, 0, 5, "AAAAAAAA", -1, "" },
	{ ZC_R_PPC_UADDR16, 2, 0, 1, "AAAA", 0, "0001" },
	{ ZC_R_PPC_ADDR16_LO, 2, 0, 0x12345678, "AAAA", 0, "5678" },
	{ ZC_R_PPC_ADDR16_LO, 2, 0, -1, "AAAA", 0, "FFFF" },
	{ ZC_R_PPC_ADDR16_HI, 2, 0, 0x12345678, "AAAA", 0, "1234" },
	{ ZC_R_PPC_ADDR16_HI, 2, 0, -65536, "AAAA", 0, "FFFF" },
	{ ZC_R_PPC_ADDR16_HA, 2, 0, 0x12345678, "AAAA", 0, "1234" },
	{ ZC_R_PPC_ADDR16_HA, 2, 0, 0x12347FFF, "AAAA", 0, "1234" },
	{ ZC_R_PPC_ADDR16_HA, 2, 0, 0x12348000, "AAAA", 0, "1235" },
	{ ZC_R_PPC_ADDR16_HA, 2, 0, 0x1234FFFF, "AAAA", 0, "1235" },
	{ ZC_R_PPC_ADDR16_HA, 2, 0, -1, "AAAA", 0, "0000" },
	{ ZC_R_PPC_ADDR16_HA, 2, 0, 0x7FFFFFFF, "AAAA", 0, "8000" },
	{ ZC_R_PPC_REL16, 2, 1, -2, "AAAA", 0, "FFFE" },
	{ ZC_R_PPC_REL16, 2, 1, 32768, "AAAA", -1, "" },
	{ ZC_R_PPC_REL16, 2, 1, 32767, "AAAA", 0, "7FFF" },
	{ ZC_R_PPC_REL16, 2, 1, -32768, "AAAA", 0, "8000" },
	{ ZC_R_PPC_REL16, 2, 1, -32769, "AAAA", -1, "" },
	{ ZC_R_PPC64_ADDR16_HIGHER, 2, 0, 0x000123456789ABCD, "AAAA", 0, "2345" },
	{ ZC_R_PPC64_ADDR16_HIGHERA, 2, 0, 0x00002345FFFF8000, "AAAA", 0, "2346" },
	{ ZC_R_PPC64_ADDR16_HIGHERA, 2, 0, 0x000023457FFF7FFF, "AAAA", 0, "2345" },
	{ ZC_R_PPC64_ADDR16_HIGHEST, 2, 0, 0x4567000000000000, "AAAA", 0, "4567" },
	{ ZC_R_PPC64_ADDR16_HIGHESTA, 2, 0, 0x1234FFFFFFFF8000, "AAAA", 0, "1235" },
	{ ZC_R_PPC64_ADDR16_HIGHESTA, 2, 0, 0x12347FFFFFFF7FFF, "AAAA", 0, "1234" },
	/* DS forms keep the two low bits of the halfword. */
	{ ZC_R_PPC64_ADDR16_DS, 2, 0, 8, "0003", 0, "000B" },
	{ ZC_R_PPC64_ADDR16_DS, 2, 0, 6, "0003", -1, "" },
	{ ZC_R_PPC64_ADDR16_DS, 2, 0, -8, "0001", 0, "FFF9" },
	{ ZC_R_PPC64_ADDR16_DS, 2, 0, -32768, "0002", 0, "8002" },
	{ ZC_R_PPC64_ADDR16_DS, 2, 0, 65532, "0000", 0, "FFFC" },
	{ ZC_R_PPC64_ADDR16_DS, 2, 0, -32772, "0000", -1, "" },
	{ ZC_R_PPC64_ADDR16_DS, 2, 0, 65536, "0000", -1, "" },
	{ ZC_R_PPC64_ADDR16_LO_DS, 2, 0, 0x12345678, "0001", 0, "5679" },
	{ ZC_R_PPC64_ADDR16_LO_DS, 2, 0, 0x12345679, "0001", -1, "" },
	/* Data words. */
	{ ZC_R_PPC_ADDR32, 4, 0, 4294967295, "AAAAAAAA", 0, "FFFFFFFF" },
	{ ZC_R_PPC_ADDR32, 4, 0, -2147483648, "AAAAAAAA", 0, "80000000" },
	{ ZC_R_PPC_ADDR32, 4, 0, 4294967296, "AAAAAAAA", -1, "" },
	{ ZC_R_PPC_UADDR32, 4, 0, 5, "AAAAAAAA", 0, "00000005" },
	{ ZC_R_PPC_REL32, 4, 1, -4, "AAAAAAAA", 0, "FFFFFFFC" },
	{ ZC_R_PPC_REL32, 4, 1, 2147483647, "AAAAAAAA", 0, "7FFFFFFF" },
	{ ZC_R_PPC_REL32, 4, 1, 2147483648, "AAAAAAAA", -1, "" },
	{ ZC_R_PPC_REL32, 4, 1, -2147483647 - 1, "AAAAAAAA", 0, "80000000" },
	{ ZC_R_PPC_REL32, 4, 1, -2147483649, "AAAAAAAA", -1, "" },
	{ ZC_R_PPC64_ADDR64, 8, 0, -1, "AAAAAAAAAAAAAAAA", 0, "FFFFFFFFFFFFFFFF" },
	{ ZC_R_PPC64_ADDR64, 8, 0, 0x123456789ABCDEF0, "AAAAAAAAAAAAAAAA", 0, "123456789ABCDEF0" },
	{ ZC_R_PPC64_REL64, 8, 1, -8, "AAAAAAAAAAAAAAAA", 0, "FFFFFFFFFFFFFFF8" },
	{ ZC_R_PPC64_ADDR64, 4, 0, 1, "AAAAAAAA", -1, "" },
	/* The halves of a folded difference are written like the absolute halves. */
	{ ZC_R_PPC64_REL16_HA, 2, 1, 0x12348000, "AAAA", 0, "1235" },
	{ ZC_R_PPC64_REL16_HA, 2, 1, -1, "AAAA", 0, "0000" },
	{ ZC_R_PPC64_REL16_LO, 2, 1, 0x12345678, "AAAA", 0, "5678" },
	{ ZC_R_PPC64_REL16_HI, 2, 1, -65536, "AAAA", 0, "FFFF" },
	{ ZC_R_PPC64_REL16_HI, 2, 1, 0x12348000, "AAAA", 0, "1234" },
	/* The types the linker computes stay relocations when PC-relative, and refuse a constant otherwise. */
	{ ZC_R_PPC64_REL16_HIGH, 2, 1, 8, "AAAA", 1, "" },
	{ ZC_R_PPC64_TOC16_HA, 2, 0, 8, "AAAA", -1, "" },
	{ ZC_R_PPC_GOT16, 2, 0, 8, "AAAA", -1, "" },
	{ ZC_R_PPC_TPREL16, 2, 0, 8, "AAAA", -1, "" },
};

/*
 * The data relocations of the two modes: size, PC-relative, modifier, and the type each mode gives (0 for none).
 */
struct data_reloc_case {
	unsigned size;
	int pc_relative;
	unsigned modifier;
	uint32_t type32;
	uint32_t type64;
};

static const struct data_reloc_case data_reloc_cases[] = {
	{ 1, 0, 0, 0, 0 },
	{ 2, 0, 0, ZC_R_PPC_ADDR16, ZC_R_PPC64_ADDR16 },
	{ 4, 0, 0, ZC_R_PPC_ADDR32, ZC_R_PPC64_ADDR32 },
	{ 8, 0, 0, 0, ZC_R_PPC64_ADDR64 },
	{ 2, 1, 0, ZC_R_PPC_REL16, ZC_R_PPC64_REL16 },
	{ 4, 1, 0, ZC_R_PPC_REL32, ZC_R_PPC64_REL32 },
	{ 8, 1, 0, 0, ZC_R_PPC64_REL64 },
	{ 2, 0, PPC_MOD_L, ZC_R_PPC_ADDR16_LO, ZC_R_PPC64_ADDR16_LO },
	{ 2, 0, PPC_MOD_H, ZC_R_PPC_ADDR16_HI, ZC_R_PPC64_ADDR16_HI },
	{ 2, 0, PPC_MOD_HA, ZC_R_PPC_ADDR16_HA, ZC_R_PPC64_ADDR16_HA },
	{ 2, 0, PPC_MOD_HIGHER, 0, ZC_R_PPC64_ADDR16_HIGHER },
	{ 2, 0, PPC_MOD_HIGHERA, 0, ZC_R_PPC64_ADDR16_HIGHERA },
	{ 2, 0, PPC_MOD_HIGHEST, 0, ZC_R_PPC64_ADDR16_HIGHEST },
	{ 2, 0, PPC_MOD_GOT, 0, 0 },
	{ 2, 0, PPC_MOD_HIGHESTA, 0, ZC_R_PPC64_ADDR16_HIGHESTA },
	{ 4, 0, PPC_MOD_L, 0, 0 },
	{ 4, 1, PPC_MOD_HA, 0, 0 },
	{ 3, 0, 0, 0, 0 },
	{ 1, 1, 0, 0, 0 },
	{ 3, 1, 0, 0, 0 },
	{ 16, 1, 0, 0, 0 },
};

/*
 * Texts every mode refuses, with the reason in the comment of the group.
 */
static const char *const refused_texts[] = {
	/* An unknown instruction, a wrong count, or a wrong kind of operand. */
	"foo", "addi %r3, %r4", "addi %r3, %r4, 1, 2", "addi %r3, %r4, %r5", "addi %f3, %r4, 1", "fadd %r1, %r2, %r3",
	"lwz %r3, 8", "lwz %r3, %r4", "mflr", "blr %r3", "nop 1", "addi 3, 4, 5, 6, 7, 8", "li %r3", "stw 8(%r3), %r4",
	"lwz %r3, 8(%f1)", "lwz %r3, 8(%r40)", "addi %r32, %r4, 1", "addi %r3, %r4, %r40", "addi %r3, %foo, 1", "addi 32, 4, 1",
	/* A value out of the range of its field. */
	"addi %r3, %r4, 32768", "addi %r3, %r4, -32769", "addis %r3, %r4, 65536", "addis %r3, %r4, -32769", "lis %r3, 65536",
	"ori %r3, %r4, -1", "ori %r3, %r4, 65536", "andi. %r3, %r4, 65536", "cmplwi %r3, -1", "cmpwi %r3, 32768",
	"lwz %r3, 32768(%r4)", "lwz %r3, -32769(%r4)", "slwi %r3, %r4, 32", "srwi %r3, %r4, -1", "clrlwi %r3, %r4, 32",
	"rlwinm %r3, %r4, 32, 0, 0", "rlwinm %r3, %r4, 0, 32, 0", "rlwinm %r3, %r4, 0, 0, 32", "srawi %r3, %r4, 32",
	"cmpwi 8, %r3, 0", "cmpw %cr8, %r3, %r4", "mtcrf 256, %r3", "mfspr %r3, 1024", "bc 32, 0, 1f\n1:", "bc 0, 32, 1f\n1:",
	"creqv 32, 0, 0", "crset 32", "tw 32, %r3, %r4", "mtfsf 256, %f1", "sync 4", "extlwi %r3, %r4, 0, 1", "extlwi %r3, %r4, 33, 1",
	/* A branch target that is not a symbol, or is not reachable. */
	"bl 8", "b 0", "bne 8", "beq %cr1, 4", "bc 12, 2, 8", "ba 6", "ba 33554432", "ba -33554436", "bca 12, 2, 32768", "bca 12, 2, 2",
	/* A modifier where it does not belong. */
	"b foo@ha", "bne foo@plt", "bl foo@got", "bl foo@l", "ba foo@plt", "addi %r3, %r4, foo@plt", "addi %r3, %r4, foo@localentry",
	"addi %r3, %r4, 5@got", "addi %r3, %r4, 5@toc@l", "addi %r3, %r4, 5@plt", "subi %r3, %r4, foo", "subi %r3, %r4, 5@l",
	"addi %r3, %r4, foo@bogus", "addi %r3, %r4, foo@l@l", "addi %r3, %r4, foo@got@plt", "addi %r3, %r4, foo@toc@higher",
	"addi %r3, %r4, foo@", "addi %r3, %r4, foo@@l", "lwz %r3, foo@h(%r4)@l",
	/* A symbol where only a number can be. */
	"slwi %r3, %r4, %r5", "cmpwi %r3, %r4, 0", "addi 3@l, %r4, 1", "slwi %r3, %r4, 2@l", "lwz %r3, 8(%r4)@l",
	"addi %r3, %r4, (foo)@abcdefghijklmnopqrstuvwx", "addi %r3, %r4, (foo)@abcdefghijklmnopqrstuvw", "bc %r12, 2, 1f\n1:", "tw %r3, %r4, %r5", "mtcrf %r3, %r4",
	"slwi %r3, %r4, foo", "bc foo, 0, 1f\n1:", "mtcrf foo, %r3", "cmpwi foo, %r3, 0", "twi foo, %r3, 0",
	/* A malformed operand. */
	"addi %r3, %r4,", "addi %r3 %r4, 1", "lwz %r3, 8(%r4", "lwz %r3, 8()", "lwz %r3, 8(%r4)(%r5)", "lwz %r3, 8(foo)", "addi %r3, %r4, 1 2",
};

/*
 * Texts only the 64-bit mode accepts, written the way the 32-bit mode must refuse them.
 */
static const char *const only64_texts[] = {
	"ld %r3, 8(%r4)", "ldu %r3, 8(%r4)", "lwa %r3, 8(%r4)", "std %r3, 8(%r4)", "stdu %r3, 8(%r4)", "ldx %r3, %r4, %r5", "stdx %r3, %r4, %r5",
	"ldarx %r3, %r4, %r5", "stdcx. %r3, %r4, %r5", "mulld %r3, %r4, %r5", "mulhd %r3, %r4, %r5", "mulhdu %r3, %r4, %r5", "divd %r3, %r4, %r5",
	"divdu %r3, %r4, %r5", "sld %r3, %r4, %r5", "srd %r3, %r4, %r5", "srad %r3, %r4, %r5", "sradi %r3, %r4, 3", "extsw %r3, %r4",
	"rldicl %r3, %r4, 0, 32", "rldicr %r3, %r4, 0, 31", "rldic %r3, %r4, 1, 2", "sldi %r3, %r4, 3", "srdi %r3, %r4, 3", "clrldi %r3, %r4, 32",
	"clrrdi %r3, %r4, 4", "cmpd %r3, %r4", "cmpld %r3, %r4", "cmpdi %r3, 0", "cmpldi %r3, 0", "cmpi 0, 1, %r3, 0", "cmpli 0, 1, %r3, 0",
	"cmp 0, 1, %r3, %r4", "cmpl 0, 1, %r3, %r4", "fctidz %f1, %f2", "fcfid %f1, %f2", "lwsync", "extsw. %r3, %r4",
	"addis %r3, %r2, foo@toc@ha", "addi %r3, %r3, foo@toc@l", "addi %r3, %r3, foo@toc", "addis %r3, %r3, foo@toc@h",
	"lis %r3, foo@higher", "ori %r3, %r3, foo@highera", "lis %r3, foo@highest", "ori %r3, %r3, foo@highesta", "lis %r3, 5@higher",
};

/*
 * Texts the 64-bit mode refuses (and the 32-bit mode too, when not listed above).
 */
static const char *const refused_64_texts[] = {
	"ld %r3, 2(%r4)", "ld %r3, 32768(%r4)", "ld %r3, -32772(%r4)", "std %r3, 6(%r4)", "ld %r3, foo@h(%r4)", "ld %r3, foo@ha(%r4)",
	"ld %r3, foo@got@ha(%r4)", "ld %r3, foo@toc@h(%r4)", "ld %r3, foo@higher(%r4)", "ld %r3, (foo-1b)@l(%r4)", "ld %r3, 5@l(%r4)",
	"lwz %r3, foo@got@l(%r4)\nstd %r3, 3(%r4)", "sradi %r3, %r4, 64", "rldicl %r3, %r4, 64, 0", "rldicl %r3, %r4, 0, 64", "sldi %r3, %r4, 64",
	"cmpd 8, %r3, %r4", "lis %r3, foo@localentry",
};

/*
 * The instructions the formatter writes, one per row: the mode, the instruction, and the canonical text.
 *
 * The instruction is "mnemonic operand,operand..." where an operand is rN, fN,
 * crN (registers), iN (a number), dN:rB (a displacement and a base), sN or
 * sN+V (the symbol of id N with a constant), mK (the modifier number K,
 * written after a symbol operand as "sN@mK"), and tN (a branch distance,
 * which is a number).  The expected text follows the canonical rules: the
 * extended mnemonic of the first table row that reads the word, registers as
 * %r3, a displacement written even when 0, a relative target as .+N or .-N, a
 * compare writes its CR field only when it is not 0, a record form keeps its
 * '.' after the mnemonic.
 */
struct format_row {
	int mode64;
	const char *instruction;
	const char *expected;
	const char *derivation;
};

static const struct format_row format_rows[] = {
	{ 0, "addi r3,r4,i5", "addi\t%r3, %r4, 5", "basic form" },
	{ 0, "addi r3,i0,i5", "li\t%r3, 5", "addi with rA 0 is li" },
	{ 0, "addi r3,r0,i-5", "li\t%r3, -5", "rA given as register 0 too" },
	{ 0, "addis r3,i0,i-1", "lis\t%r3, -1", "addis with rA 0 is lis; SI is signed" },
	{ 0, "addis r3,r4,i2", "addis\t%r3, %r4, 2", "basic form" },
	{ 0, "or r3,r4,r4", "mr\t%r3, %r4", "or with rS = rB is mr" },
	{ 0, "or r3,r4,r5", "or\t%r3, %r4, %r5", "different registers: basic" },
	{ 0, "nor r3,r4,r4", "not\t%r3, %r4", "nor with rS = rB is not" },
	{ 0, "ori r0,r0,i0", "nop", "ori 0,0,0 is nop" },
	{ 0, "ori r3,r3,i0", "ori\t%r3, %r3, 0", "other registers: basic" },
	{ 0, "rlwinm r3,r4,i2,i0,i29", "slwi\t%r3, %r4, 2", "sh n, mb 0, me 31-n" },
	{ 0, "rlwinm r3,r4,i30,i2,i31", "srwi\t%r3, %r4, 2", "sh 32-n, mb n, me 31" },
	{ 0, "rlwinm r3,r4,i0,i16,i31", "clrlwi\t%r3, %r4, 16", "sh 0, mb n, me 31" },
	{ 0, "rlwinm r3,r4,i0,i0,i27", "clrrwi\t%r3, %r4, 4", "sh 0, mb 0, me 31-n" },
	{ 0, "rlwinm r3,r4,i5,i0,i31", "rotlwi\t%r3, %r4, 5", "sh n, mb 0, me 31" },
	{ 0, "rlwinm r3,r4,i0,i0,i31", "rlwinm\t%r3, %r4, 0, 0, 31", "n = 0 is no extended form" },
	{ 0, "rlwinm r3,r4,i3,i5,i20", "rlwinm\t%r3, %r4, 3, 5, 20", "no extended form fits" },
	{ 0, "slwi r3,r4,i0", "rlwinm\t%r3, %r4, 0, 0, 31", "slwi 0 reads as the basic form" },
	{ 0, "extlwi r3,r4,i8,i4", "rlwinm\t%r3, %r4, 4, 0, 7", "extlwi has no canonical text" },
	{ 1, "rldicr r3,r4,i3,i60", "sldi\t%r3, %r4, 3", "rldicr sh n, me 63-n" },
	{ 1, "rldicl r3,r4,i61,i3", "srdi\t%r3, %r4, 3", "rldicl sh 64-n, mb n" },
	{ 1, "rldicl r3,r4,i0,i32", "clrldi\t%r3, %r4, 32", "rldicl sh 0, mb n" },
	{ 1, "rldicr r3,r4,i0,i59", "clrrdi\t%r3, %r4, 4", "rldicr sh 0, me 63-n" },
	{ 1, "rldicl r3,r4,i5,i7", "rldicl\t%r3, %r4, 5, 7", "no extended form fits" },
	{ 1, "sldi r3,r4,i40", "sldi\t%r3, %r4, 40", "sh 40 is above 31: the split field" },
	{ 0, "cmpi i0,i0,r3,i5", "cmpwi\t%r3, 5", "cr0 is left out" },
	{ 0, "cmpi i1,i0,r3,i5", "cmpwi\t%cr1, %r3, 5", "another field is written" },
	{ 1, "cmpi i0,i1,r3,i5", "cmpdi\t%r3, 5", "L 1 in the 64-bit mode" },
	{ 0, "cmpl i0,i0,r3,r4", "cmplw\t%r3, %r4", "cmpl L 0" },
	{ 1, "cmpli i2,i1,r3,i5", "cmpldi\t%cr2, %r3, 5", "cmpli L 1 cr2" },
	{ 0, "bc i12,i2,t8", "beq\t.+8", "BO 12, BI 2: beq" },
	{ 0, "bc i4,i2,t-4", "bne\t.-4", "BO 4, BI 2: bne" },
	{ 0, "bc i12,i6,t8", "beq\t%cr1, .+8", "BI 6 is cr1 eq" },
	{ 0, "bc i4,i0,t8", "bge\t.+8", "BO 4, BI 0: bge" },
	{ 0, "bc i12,i3,t8", "bun\t.+8", "BI 3 is the summary overflow bit" },
	{ 0, "bc i16,i0,t8", "bc\t16, 0, .+8", "BO 16 is no extended form" },
	{ 0, "bc i13,i2,t8", "bc\t13, 2, .+8", "a hint bit in BO makes it the basic form" },
	{ 0, "bcl i20,i31,t4", "bcl\t20, 31, .+4", "LK 1 keeps the basic form" },
	{ 0, "bca i12,i2,i8", "bca\t12, 2, 8", "AA 1 keeps the basic form; the target is an address" },
	{ 0, "bclr i20,i0", "blr", "BO 20, BI 0: blr" },
	{ 0, "bclr i12,i2", "beqlr", "BO 12, BI 2: beqlr" },
	{ 0, "bclr i12,i6", "beqlr\t%cr1", "cr1" },
	{ 0, "bcctr i20,i0", "bctr", "bctr" },
	{ 0, "bcctrl i20,i0", "bctrl", "bctrl" },
	{ 0, "bclrl i20,i0", "bclrl\t20, 0", "no blrl in the canonical text" },
	{ 0, "blrl", "bclrl\t20, 0", "blrl is read as the basic form" },
	{ 0, "bclr i20,i3", "bclr\t20, 3", "BI other than 0 with BO 20" },
	{ 0, "b t8", "b\t.+8", "relative" },
	{ 0, "bl t-4", "bl\t.-4", "relative backward" },
	{ 0, "ba i-4", "ba\t-4", "an absolute address is a signed decimal" },
	{ 0, "bla i256", "bla\t256", "absolute with LK" },
	{ 0, "mfspr r3,i8", "mflr\t%r3", "SPR 8" },
	{ 0, "mtspr i9,r3", "mtctr\t%r3", "SPR 9" },
	{ 0, "mfspr r3,i1", "mfxer\t%r3", "SPR 1" },
	{ 0, "mfspr r3,i287", "mfspr\t%r3, 287", "another SPR" },
	{ 0, "tw i31,i0,i0", "trap", "tw 31,0,0" },
	{ 0, "tw i4,r3,r4", "tw\t4, %r3, %r4", "basic" },
	{ 0, "creqv i6,i6,i6", "crset\t6", "creqv bx,bx,bx" },
	{ 0, "crxor i6,i6,i6", "crclr\t6", "crxor bx,bx,bx" },
	{ 0, "creqv i1,i2,i3", "creqv\t1, 2, 3", "basic" },
	{ 0, "sync", "sync", "L 0" },
	{ 1, "sync i1", "lwsync", "sync 1 is lwsync in the 64-bit mode" },
	{ 0, "sync i1", "sync\t1", "and stays sync 1 in the 32-bit mode" },
	{ 0, "lwz r3,d8:r4", "lwz\t%r3, 8(%r4)", "D-form load" },
	{ 0, "lwz r3,d8:r0", "lwz\t%r3, 8(%r0)", "rA 0 in a memory operand is written %r0" },
	{ 0, "lwz r3,d0:r1", "lwz\t%r3, 0(%r1)", "a displacement of 0 is written" },
	{ 1, "ld r3,d-8:r1", "ld\t%r3, -8(%r1)", "DS-form" },
	{ 0, "stfd f1,d0:r3", "stfd\t%f1, 0(%r3)", "floating store" },
	{ 0, "fcmpu cr0,f1,f2", "fcmpu\t%cr0, %f1, %f2", "fcmpu always writes its CR field" },
	{ 0, "fmul f1,f2,f3", "fmul\t%f1, %f2, %f3", "frC is the third operand" },
	{ 0, "fmadd f1,f2,f3,f4", "fmadd\t%f1, %f2, %f3, %f4", "four operands" },
	{ 0, "or. r3,r4,r4", "mr.\t%r3, %r4", "a record form keeps the extended name with a dot" },
	{ 0, "rlwinm. r3,r4,i2,i0,i29", "slwi.\t%r3, %r4, 2", "slwi. too" },
	{ 0, "add. r3,r4,r5", "add.\t%r3, %r4, %r5", "a record form" },
	{ 0, "andi. r3,r4,i5", "andi.\t%r3, %r4, 5", "andi. has no other form" },
	{ 0, "stwcx. r3,r4,r5", "stwcx.\t%r3, %r4, %r5", "stwcx." },
	{ 0, "subi r3,r4,i5", "addi\t%r3, %r4, -5", "subi has no canonical text" },
	{ 0, "sub r3,r4,r5", "subf\t%r3, %r5, %r4", "sub is subf with the registers swapped" },
	{ 0, "la r3,d8:r4", "addi\t%r3, %r4, 8", "la is addi" },
	{ 0, "bso t8", "bun\t.+8", "bso is bun" },
	{ 0, "addi r3,r4,s7", "addi\t%r3, %r4, sym7", "a symbol is written as given" },
	{ 0, "addi r3,r4,s7+4@m1", "addi\t%r3, %r4, sym7+4@l", "with its modifier" },
	{ 0, "lwz r3,ds7@m1:r4", "lwz\t%r3, sym7@l(%r4)", "a memory operand with a symbol" },
	{ 0, "bl s7", "bl\tsym7", "a branch to a symbol" },
	{ 0, "bne s7+8", "bne\tsym7+8", "a conditional branch to a symbol" },
	{ 0, "slwi r3,r4,i1", "slwi\t%r3, %r4, 1", "the smallest n of slwi" },
	{ 0, "srwi r3,r4,i1", "srwi\t%r3, %r4, 1", "the smallest n of srwi: sh 31, mb 1" },
	{ 0, "clrlwi r3,r4,i1", "clrlwi\t%r3, %r4, 1", "the smallest n of clrlwi" },
	{ 0, "clrrwi r3,r4,i1", "clrrwi\t%r3, %r4, 1", "the smallest n of clrrwi: me 30" },
	{ 0, "rotlwi r3,r4,i1", "rotlwi\t%r3, %r4, 1", "the smallest n of rotlwi" },
	{ 0, "slwi r3,r4,i20", "slwi\t%r3, %r4, 20", "an n above 15" },
	{ 0, "srwi r3,r4,i31", "srwi\t%r3, %r4, 31", "the largest n of srwi" },
	{ 0, "rlwinm r3,r4,i20,i17,i25", "rlwinm\t%r3, %r4, 20, 17, 25", "every field above 15" },
	{ 1, "sldi r3,r4,i1", "sldi\t%r3, %r4, 1", "the smallest n of sldi" },
	{ 1, "srdi r3,r4,i1", "srdi\t%r3, %r4, 1", "the smallest n of srdi: sh 63, mb 1" },
	{ 1, "clrldi r3,r4,i1", "clrldi\t%r3, %r4, 1", "the smallest n of clrldi" },
	{ 1, "clrrdi r3,r4,i1", "clrrdi\t%r3, %r4, 1", "the smallest n of clrrdi: me 62" },
	{ 1, "clrldi r3,r4,i63", "clrldi\t%r3, %r4, 63", "the largest n of clrldi" },
	{ 0, "add r31,r30,r29", "add\t%r31, %r30, %r29", "registers above 15 in every field" },
	{ 0, "fmul f31,f30,f29", "fmul\t%f31, %f30, %f29", "frC above 15" },
	{ 0, "fmadd f31,f30,f29,f28", "fmadd\t%f31, %f30, %f29, %f28", "four registers above 15" },
	{ 0, "b t0", "b\t.+0", "a distance of 0 has a plus sign" },
	{ 0, "b t100000", "b\t.+100000", "a long distance" },
	{ 0, "b t33554428", "b\t.+33554428", "the farthest forward" },
	{ 0, "b t-33554432", "b\t.-33554432", "the farthest backward" },
	{ 0, "bc i16,i0,t20000", "bc\t16, 0, .+20000", "a BD above 0x3FFF" },
	{ 0, "bc i16,i0,t32764", "bc\t16, 0, .+32764", "the farthest forward" },
	{ 0, "bc i16,i0,t-32768", "bc\t16, 0, .-32768", "the farthest backward" },
	{ 0, "ba i33554428", "ba\t33554428", "the highest absolute address" },
	{ 0, "ba i-33554432", "ba\t-33554432", "the lowest absolute address" },
	{ 0, "addi r3,r4,i20000", "addi\t%r3, %r4, 20000", "an immediate above 0x3FFF" },
	{ 0, "addi r3,r4,i32767", "addi\t%r3, %r4, 32767", "the largest SI" },
	{ 0, "addi r3,r4,i-32768", "addi\t%r3, %r4, -32768", "the smallest SI" },
	{ 0, "addis r3,i0,i-32768", "lis\t%r3, -32768", "the smallest SI of lis" },
	{ 0, "ori r3,r4,i65535", "ori\t%r3, %r4, 65535", "the largest UI" },
	{ 0, "ori r3,r4,i40000", "ori\t%r3, %r4, 40000", "a UI above 0x7FFF is not negative" },
	{ 0, "lwz r3,d20000:r4", "lwz\t%r3, 20000(%r4)", "a displacement above 0x3FFF" },
	{ 0, "lwz r3,d-32768:r4", "lwz\t%r3, -32768(%r4)", "the smallest displacement" },
	{ 0, "lwz r3,d32767:r31", "lwz\t%r3, 32767(%r31)", "the largest displacement, the largest base" },
	{ 1, "ld r3,d20000:r4", "ld\t%r3, 20000(%r4)", "a DS displacement above 0x3FFF" },
	{ 1, "ld r3,d-32768:r4", "ld\t%r3, -32768(%r4)", "the smallest DS displacement" },
	{ 1, "ld r3,d32764:r4", "ld\t%r3, 32764(%r4)", "the largest DS displacement" },
	{ 0, "mfspr r3,i1000", "mfspr\t%r3, 1000", "an SPR with both halves" },
	{ 0, "mtcrf i255,r3", "mtcrf\t255, %r3", "the field mask" },
	{ 0, "mtfsf i255,f1", "mtfsf\t255, %f1", "the field mask of mtfsf" },
	{ 0, "twi i31,r3,i-1", "twi\t31, %r3, -1", "twi with a negative SI" },
	{ 0, "creqv i1,i2,i31", "creqv\t1, 2, 31", "CR bits above 15 in the B field" },
	{ 0, "crxor i20,i21,i22", "crxor\t20, 21, 22", "CR bits above 15 in every field" },
	{ 0, "bc i16,i20,t8", "bc\t16, 20, .+8", "BI above 15, with a BO that has no extended form" },
	{ 0, "bc i12,i20,t8", "blt\t%cr5, .+8", "BI 20 is the LT bit of cr5" },
	{ 1, "lwa r3,d8:r4", "lwa\t%r3, 8(%r4)", "lwa has xo 2 in the low bits" },
	{ 1, "ldu r3,d8:r4", "ldu\t%r3, 8(%r4)", "ldu has xo 1" },
	{ 0, "addis r2,r2,s7~8@m3", "addis\t%r2, %r2, sym7-sym8@ha", "a difference of two symbols with its modifier" },
	{ 0, "addi r3,r4,s7+4~8", "addi\t%r3, %r4, sym7-sym8+4", "a difference with a constant" },
	{ 1, "add r9,r9,s1@m28", "add\t%r9, %r9, sym1@tls", "the thread pointer operand keeps its modifier" },
	{ 0, "addi r3,r3,s2@m19", "addi\t%r3, %r3, sym2@tprel@l", "the half of a thread-pointer offset" },
	{ 1, "ld r9,ds3@m23:r9", "ld\t%r9, sym3@got@tprel@l(%r9)", "a DS-form load of a GOT entry of the thread-pointer offset" },
	{ 0, "addi r3,r3,s4@m27", "addi\t%r3, %r3, sym4@got@tlsgd@ha", "the adjusted high half of the general-dynamic entry" },
};
static void open_diagnostic_stream(void);
static void make_test_ops(void);
static int assemble_text(int mode64, const char *text, struct zc_obj *obj, struct zc_diag *diag);
static size_t parse_hex(const char *hex, unsigned char *out, size_t capacity);
static const struct zc_obj_section *text_section(const struct zc_obj *obj);
static void format_bytes(const unsigned char *bytes, size_t length, char *out, size_t capacity);
static void check_bytes(const char *text, const unsigned char *actual, size_t actual_length, const unsigned char *expected, size_t expected_length);
static void check_expected_words(int mode64, const char *text, const char *words);
static void check_rejected(int mode64, const char *text);
static void check_accepted(int mode64, const char *text);
static void check_one_reloc(const struct ppc_reloc_vector *vector);
static void check_idiom(int mode64, const char *text, size_t length, unsigned relocation_count);
static void check_range_text(int mode64, const char *prefix, unsigned long skip, const char *suffix, int accepted);
static struct ppc_asm_operand op_gpr(unsigned number);
static struct ppc_asm_operand op_number(int64_t value);
static struct ppc_asm_operand op_symbol(uint32_t symbol, uint32_t minus_symbol, int64_t value, unsigned modifier);
static struct ppc_asm_operand op_mem(const struct ppc_asm_operand *displacement, unsigned base);
static int build_instruction(const char *spec, struct ppc_asm_inst *inst, char *storage, size_t storage_size);
static void check_format_row(const struct format_row *row);
static void check_encode_fixup(const char *name, enum ppc_mode mode, const struct ppc_asm_inst *inst, uint32_t word, int fixups, unsigned offset, enum ppc_field field, uint32_t type, int pc_relative);
static void test_enc_vectors_64(void);
static void test_enc_vectors_32(void);
static void test_enc_half16_place(void);
static void test_enc_modifiers(void);
static void test_enc_apply_fixup(void);
static void test_enc_errors(void);
static void test_enc_format(void);
static void test_enc_data_and_fill(void);
static void check_tls_call(int mode64, const char *text, uint32_t first_type, uint32_t second_type);
static void test_enc_tls(void);
static int local_entry_code1_directive(struct as_ctx *ctx, const char *name, struct as_lexer *lex);
static void test_enc_local_entry(void);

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
 * Fills the test targets and the operation tables the assembler core is given.
 */
static void
make_test_ops(void)
{
	/* The tables are the ones the assembler core picks for the two CPUs, which are the encoder's own. */
	test_ops_32 = *as_target_ops_for(ZC_ARCH_PPC32);
	CHECK(as_target_ops_for(ZC_ARCH_PPC32) == &p32_as_target_ops);
	test_target_32 = test_ops_32.target;
	CHECK(test_target_32 == &zc_target_ppc32);
	test_ops_64 = *as_target_ops_for(ZC_ARCH_PPC64);
	CHECK(as_target_ops_for(ZC_ARCH_PPC64) == &p64_as_target_ops);
	test_target_64 = test_ops_64.target;
	CHECK(test_target_64 == &zc_target_ppc64);
}

/*
 * Assembles a text in a mode: 0, or -1 when the assembler reported an error.
 */
static int
assemble_text(
	int mode64,
	const char *text,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	const struct zc_target *target;
	const struct as_target_ops *ops;
	int status;

	/* Takes the target and the operation table of the mode. */
	target = test_target_32;
	ops = &test_ops_32;
	if (mode64) {
		target = test_target_64;
		ops = &test_ops_64;
	}

	/* Starts a fresh diagnostic sink and an empty object for the text. */
	open_diagnostic_stream();
	zc_diag_init(diag, "test_ppc_enc", diagnostic_stream);
	zc_obj_init(obj, target);

	/* Assembles the text. */
	status = as_assemble_ops("test.s", text, strlen(text), target, ops, obj, diag);

	/* Reports whether the assembly succeeded. */
	return status;
}

/*
 * Reads hex digits into bytes: pairs of digits, any spaces between ignored. Returns the number of bytes.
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
	int half;

	/* Takes two hex digits at a time and skips the spaces between. */
	count = 0;
	value = 0;
	half = 0;
	while (*hex != '\0') {
		if (*hex == ' ') {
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
		if (half) {
			if (count >= capacity)
				zc_internal_error(__FILE__, __LINE__, "expected bytes too long");
			out[count] = (unsigned char)value;
			count++;
			value = 0;
			half = 0;
		} else {
			half = 1;
		}
		hex++;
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

	/* Each byte takes two digits, and a space after every fourth. */
	used = 0;
	out[0] = '\0';
	for (index = 0;
	     index < length;
	     index++) {
		if (used + 4 > capacity)
			break;
		sprintf(out + used, "%02X", (unsigned)bytes[index]);
		used += 2;
		if ((index % 4) == 3) {
			out[used] = ' ';
			used++;
			out[used] = '\0';
		}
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
 * Assembles a text that must succeed and checks its bytes (hex words) and that it left no relocation.
 */
static void
check_expected_words(
	int mode64,
	const char *text,
	const char *words)
{
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	unsigned char expected[BYTES_SIZE];
	size_t expected_length;
	int status;

	/* The text must assemble without an error. */
	status = assemble_text(mode64, text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		sprintf(check_message, "[%.300s] did not assemble", text);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}

	/* Compares the bytes and expects no relocation. */
	expected_length = parse_hex(words, expected, sizeof(expected));
	section = text_section(&obj);
	check_bytes(text, section->data.data, section->data.length, expected, expected_length);
	check_count++;
	if (section->relocs.count != 0) {
		sprintf(check_message, "[%.300s] left %lu relocations", text, (unsigned long)section->relocs.count);
		check_fail(__FILE__, __LINE__, check_message);
	}
	zc_obj_free(&obj);
}

/*
 * Checks that a text is refused with at least one error.
 */
static void
check_rejected(
	int mode64,
	const char *text)
{
	struct zc_obj obj;
	struct zc_diag diag;
	int status;

	/* Assembles the text, which must fail and say so. */
	status = assemble_text(mode64, text, &obj, &diag);
	check_count++;
	if (status == 0 || diag.error_count == 0) {
		sprintf(check_message, "[%.300s] was accepted in the %d-bit mode", text, mode64 ? 64 : 32);
		check_fail(__FILE__, __LINE__, check_message);
	}
	zc_obj_free(&obj);
}

/*
 * Checks that a text assembles without an error.
 */
static void
check_accepted(
	int mode64,
	const char *text)
{
	struct zc_obj obj;
	struct zc_diag diag;
	int status;

	/* Assembles the text, which must succeed. */
	status = assemble_text(mode64, text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		sprintf(check_message, "[%.300s] was refused in the %d-bit mode", text, mode64 ? 64 : 32);
		check_fail(__FILE__, __LINE__, check_message);
	}
	zc_obj_free(&obj);
}

/*
 * Checks one relocation row: the word with its field left zero, and the one relocation of .text with the symbol foo.
 */
static void
check_one_reloc(
	const struct ppc_reloc_vector *vector)
{
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	unsigned char expected[BYTES_SIZE];
	size_t expected_length;
	int status;

	/* The text must assemble without an error. */
	status = assemble_text(vector->mode64, vector->text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		sprintf(check_message, "[%.300s] did not assemble in the %d-bit mode", vector->text, vector->mode64 ? 64 : 32);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}

	/* The bytes are the word with the field zero. */
	expected_length = parse_hex(vector->words, expected, sizeof(expected));
	section = text_section(&obj);
	check_bytes(vector->text, section->data.data, section->data.length, expected, expected_length);

	/* Exactly one relocation, of the type, at the offset, with the addend, against foo. */
	check_count++;
	if (section->relocs.count != 1) {
		sprintf(check_message, "[%.300s] left %lu relocations, expected 1", vector->text, (unsigned long)section->relocs.count);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}
	reloc = zc_vec_at(&section->relocs, 0);
	check_count++;
	if (reloc->type != vector->type || reloc->offset != vector->offset || reloc->addend != vector->addend) {
		sprintf(check_message, "[%.300s] (%d-bit) relocation is type %u at %lu addend %ld, expected type %u at %lu addend %ld",
			vector->text, vector->mode64 ? 64 : 32,
			(unsigned)reloc->type, (unsigned long)reloc->offset, (long)reloc->addend,
			(unsigned)vector->type, (unsigned long)vector->offset, (long)vector->addend);
		check_fail(__FILE__, __LINE__, check_message);
	}
	symbol = zc_obj_symbol_at(&obj, reloc->symbol);
	CHECK_STR(symbol->name, "foo");
	zc_obj_free(&obj);
}

/*
 * Assembles a text of the start files' kind and checks its size and how many relocations it leaves.
 */
static void
check_idiom(
	int mode64,
	const char *text,
	size_t length,
	unsigned relocation_count)
{
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	int status;

	/* The text must assemble without an error. */
	status = assemble_text(mode64, text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		sprintf(check_message, "[%.300s] did not assemble in the %d-bit mode", text, mode64 ? 64 : 32);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}

	/* Every instruction is one word; the unresolved references are relocations. */
	section = text_section(&obj);
	CHECK_U64(section->data.length, length);
	CHECK_U64(section->relocs.count, relocation_count);
	zc_obj_free(&obj);
}

/*
 * Assembles "prefix", skip bytes of space, "suffix" and checks that the branch in it is accepted or refused.
 */
static void
check_range_text(
	int mode64,
	const char *prefix,
	unsigned long skip,
	const char *suffix,
	int accepted)
{
	char text[TEXT_SIZE];

	/* Builds the text: the space between the branch and its label decides the distance. */
	sprintf(text, "%s.skip %lu\n%s", prefix, skip, suffix);

	/* Checks the outcome. */
	if (accepted)
		check_accepted(mode64, text);
	else
		check_rejected(mode64, text);
}

/*
 * Makes a general register operand.
 */
static struct ppc_asm_operand
op_gpr(
	unsigned number)
{
	struct ppc_asm_operand operand;

	/* A register has a number and nothing else. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = PPC_OPD_GPR;
	operand.number = number;

	/* The operand. */
	return operand;
}

/*
 * Makes a plain number operand.
 */
static struct ppc_asm_operand
op_number(
	int64_t value)
{
	struct ppc_asm_operand operand;

	/* A constant expression. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = PPC_OPD_EXPR;
	operand.expr.is_constant = 1;
	operand.expr.value = value;

	/* The operand. */
	return operand;
}

/*
 * Makes an expression operand that holds a symbol, a symbol subtracted, a constant and a modifier.
 */
static struct ppc_asm_operand
op_symbol(
	uint32_t symbol,
	uint32_t minus_symbol,
	int64_t value,
	unsigned modifier)
{
	struct ppc_asm_operand operand;

	/* A symbolic expression. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = PPC_OPD_EXPR;
	operand.expr.symbol = symbol;
	operand.expr.minus_symbol = minus_symbol;
	operand.expr.value = value;
	operand.expr.modifier = modifier;

	/* The operand. */
	return operand;
}

/*
 * Makes a memory operand from a displacement expression and a base register.
 */
static struct ppc_asm_operand
op_mem(
	const struct ppc_asm_operand *displacement,
	unsigned base)
{
	struct ppc_asm_operand operand;

	/* The displacement is the expression of the operand. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = PPC_OPD_MEM;
	operand.expr = displacement->expr;
	operand.base = base;

	/* The operand. */
	return operand;
}

/*
 * Builds an instruction from the compact text of a format row (see format_row): 0, or -1 when the text is malformed.
 */
static int
build_instruction(
	const char *spec,
	struct ppc_asm_inst *inst,
	char *storage,
	size_t storage_size)
{
	struct ppc_asm_operand displacement;
	char *cursor;
	char *piece;
	char *colon;
	char *at;
	char *plus;
	char *tilde;
	unsigned long symbol;
	unsigned long minus_symbol;
	long value;
	unsigned modifier;
	size_t length;

	/* The text is copied so that it can be cut into pieces. */
	length = strlen(spec);
	if (length + 1 > storage_size)
		return -1;
	memcpy(storage, spec, length + 1);
	memset(inst, 0, sizeof(*inst));

	/* The mnemonic is the first word. */
	cursor = strchr(storage, ' ');
	inst->mnemonic = storage;
	if (cursor == NULL)
		return 0;
	*cursor = '\0';
	cursor++;

	/* The operands follow, separated by commas. */
	while (*cursor != '\0') {
		piece = cursor;
		cursor = strchr(piece, ',');
		if (cursor != NULL) {
			*cursor = '\0';
			cursor++;
		} else {
			cursor = piece + strlen(piece);
		}
		if (inst->operand_count == 5)
			return -1;

		/* Reads the operand by its first letter. */
		if (piece[0] == 'r') {
			inst->op[inst->operand_count] = op_gpr((unsigned)atoi(piece + 1));
		} else if (piece[0] == 'f') {
			inst->op[inst->operand_count] = op_gpr((unsigned)atoi(piece + 1));
			inst->op[inst->operand_count].kind = PPC_OPD_FPR;
		} else if (piece[0] == 'c' && piece[1] == 'r') {
			inst->op[inst->operand_count] = op_gpr((unsigned)atoi(piece + 2));
			inst->op[inst->operand_count].kind = PPC_OPD_CR;
		} else if (piece[0] == 'i' || piece[0] == 't') {
			value = atol(piece + 1);
			inst->op[inst->operand_count] = op_number((int64_t)value);
		} else if (piece[0] == 's') {
			/* sN, sN+V, sN@mK, sN+V@mK */
			modifier = 0;
			value = 0;
			at = strchr(piece, '@');
			if (at != NULL) {
				*at = '\0';
				modifier = (unsigned)atoi(at + 2);
			}
			tilde = strchr(piece, '~');
			minus_symbol = 0;
			if (tilde != NULL) {
				*tilde = '\0';
				minus_symbol = (unsigned long)atol(tilde + 1);
			}
			plus = strchr(piece, '+');
			if (plus != NULL) {
				*plus = '\0';
				value = atol(plus + 1);
			}
			symbol = (unsigned long)atol(piece + 1);
			inst->op[inst->operand_count] = op_symbol((uint32_t)symbol, (uint32_t)minus_symbol, (int64_t)value, modifier);
		} else if (piece[0] == 'd') {
			/* dV:rB or dsN[+V][@mK]:rB */
			colon = strchr(piece, ':');
			if (colon == NULL)
				return -1;
			*colon = '\0';
			if (piece[1] == 's') {
				modifier = 0;
				value = 0;
				at = strchr(piece, '@');
				if (at != NULL) {
					*at = '\0';
					modifier = (unsigned)atoi(at + 2);
				}
				plus = strchr(piece, '+');
				if (plus != NULL) {
					*plus = '\0';
					value = atol(plus + 1);
				}
				symbol = (unsigned long)atol(piece + 2);
				displacement = op_symbol((uint32_t)symbol, 0, (int64_t)value, modifier);
			} else {
				displacement = op_number((int64_t)atol(piece + 1));
			}
			inst->op[inst->operand_count] = op_mem(&displacement, (unsigned)atoi(colon + 2));
		} else {
			return -1;
		}
		inst->operand_count++;
	}

	/* Succeeded: the instruction is built. */
	return 0;
}

/*
 * Checks the text the formatter writes for one row.
 */
static void
check_format_row(
	const struct format_row *row)
{
	struct ppc_asm_inst inst;
	char storage[TEXT_SIZE];
	char text[TEXT_SIZE];
	enum ppc_mode mode;
	int status;

	/* Builds the instruction. */
	status = build_instruction(row->instruction, &inst, storage, sizeof(storage));
	check_count++;
	if (status != 0) {
		sprintf(check_message, "[%s] is not a well-formed row", row->instruction);
		check_fail(__FILE__, __LINE__, check_message);
		return;
	}

	/* Formats it in the row's mode. */
	mode = PPC_MODE_32;
	if (row->mode64)
		mode = PPC_MODE_64;
	status = ppc_format_inst(&inst, mode, text, sizeof(text));
	check_count++;
	if (status != 0) {
		sprintf(check_message, "[%s] (%d-bit) could not be formatted", row->instruction, row->mode64 ? 64 : 32);
		check_fail(__FILE__, __LINE__, check_message);
		return;
	}

	/* The text is the one the rules give. */
	check_count++;
	if (strcmp(text, row->expected) != 0) {
		sprintf(check_message, "[%s] (%d-bit) formatted as {%s} expected {%s}", row->instruction, row->mode64 ? 64 : 32, text, row->expected);
		check_fail(__FILE__, __LINE__, check_message);
	}
}

/*
 * Encodes an instruction with the encoder alone and checks the word and its one fixup (or none).
 */
static void
check_encode_fixup(
	const char *name,
	enum ppc_mode mode,
	const struct ppc_asm_inst *inst,
	uint32_t word,
	int fixups,
	unsigned offset,
	enum ppc_field field,
	uint32_t type,
	int pc_relative)
{
	struct ppc_encoded encoded;
	const char *message;
	int status;

	/* The instruction must encode. */
	message = "";
	status = ppc_encode(inst, mode, &encoded, &message);
	check_count++;
	if (status != 0) {
		sprintf(check_message, "[%s] was refused: %s", name, message);
		check_fail(__FILE__, __LINE__, check_message);
		return;
	}

	/* The word and the fixup are the ones the formats give. */
	check_count++;
	if (encoded.word != word) {
		sprintf(check_message, "[%s] encoded to %08lX expected %08lX", name, (unsigned long)encoded.word, (unsigned long)word);
		check_fail(__FILE__, __LINE__, check_message);
	}
	check_count++;
	if (encoded.fixup_count != (unsigned)fixups) {
		sprintf(check_message, "[%s] has %u fixups expected %d", name, encoded.fixup_count, fixups);
		check_fail(__FILE__, __LINE__, check_message);
		return;
	}
	if (fixups == 0)
		return;
	check_count++;
	if (encoded.fixups[0].offset != offset || encoded.fixups[0].field != field || encoded.fixups[0].reloc_type != type || encoded.fixups[0].pc_relative != pc_relative) {
		sprintf(check_message, "[%s] fixup is offset %u field %d type %u pc %d, expected offset %u field %d type %u pc %d", name,
			encoded.fixups[0].offset, (int)encoded.fixups[0].field, (unsigned)encoded.fixups[0].reloc_type, encoded.fixups[0].pc_relative,
			offset, (int)field, (unsigned)type, pc_relative);
		check_fail(__FILE__, __LINE__, check_message);
	}
}
/*
 * Assembles every row of the main table in one mode and checks the word.
 */
static void
run_vectors(
	int mode64)
{
	char words[16];
	unsigned index;

	/* One check per row that applies to the mode; the 64-bit-only rows are refused in the 32-bit mode. */
	for (index = 0;
	     index < ZC_COUNTOF(ppc_vectors);
	     index++) {
		if (ppc_vectors[index].only64 && !mode64) {
			check_rejected(0, ppc_vectors[index].text);
			continue;
		}
		sprintf(words, "%08lX", (unsigned long)ppc_vectors[index].word);
		check_expected_words(mode64, ppc_vectors[index].text, words);
	}

	/* The rows of several statements. */
	for (index = 0;
	     index < ZC_COUNTOF(ppc_text_vectors);
	     index++) {
		if (ppc_text_vectors[index].only64 && !mode64) {
			check_rejected(0, ppc_text_vectors[index].text);
			continue;
		}
		check_expected_words(mode64, ppc_text_vectors[index].text, ppc_text_vectors[index].words);
	}
}

/*
 * Checks the words of the 64-bit mode: the whole table, the doubleword instructions included.
 */
static void
test_enc_vectors_64(void)
{
	/* The tables. */
	run_vectors(1);

	/* A register may be written as its number, a CR field with or without the percent sign. */
	check_expected_words(1, "addi 3, 4, 5", "38640005");
	check_expected_words(1, "lwz 3, 8(1)", "80610008");
	check_expected_words(1, "fadd 1, 2, 3", "FC22182A");
	check_expected_words(1, "cmpwi cr1, 3, 5", "2C830005");
	check_expected_words(1, "cmpd cr1, 3, 4", "7CA32000");
	check_expected_words(1, "mtcrf 255, 3", "7C6FF120");
	check_expected_words(1, "stwx 3, 4, 5", "7C64292E");
	check_expected_words(1, "ld 3, 8(1)", "E8610008");
	check_expected_words(1, "std %r3, 0x10(%r1)", "F8610010");
	check_expected_words(1, "ld %r3, -8(%r1)", "E861FFF8");

	/* The expression of an operand may be any expression of the core: sums, parentheses, the unary minus, a hex number. */
	check_expected_words(1, "addi %r3, %r4, 2+3", "38640005");
	check_expected_words(1, "addi %r3, %r4, (1+2)*4", "3864000C");
	check_expected_words(1, "addi %r3, %r4, -(4)", "3864FFFC");
	check_expected_words(1, "addi %r3, %r4, 0x7fff", "38647FFF");
	check_expected_words(1, "lwz %r3, 4*2(%r1)", "80610008");
	check_expected_words(1, ".set N, 12\naddi %r3, %r4, N", "3864000C");
	check_expected_words(1, ".set N, 12\nlwz %r3, N(%r1)", "8061000C");

	/* Constants cut to a half by a modifier. */
	check_expected_words(1, "addis %r3, %r4, 0x12345678@ha", "3C641234");
	check_expected_words(1, "addis %r3, %r4, 0x12348000@ha", "3C641235");
	check_expected_words(1, "addis %r3, %r4, 0x12347FFF@ha", "3C641234");
	check_expected_words(1, "addi %r3, %r4, 0x12345678@l", "38645678");
	check_expected_words(1, "addis %r3, %r4, 0x12345678@h", "3C641234");
	check_expected_words(1, "addi %r3, %r4, -1@l", "3864FFFF");
	check_expected_words(1, "lis %r3, -1@h", "3C60FFFF");
	check_expected_words(1, "lis %r3, 0x123456789ABCDEF0@highest", "3C601234");
	check_expected_words(1, "ori %r3, %r3, 0x123456789ABCDEF0@higher", "60635678");
	check_expected_words(1, "ori %r3, %r3, 0x12345678FFFF8000@highera", "60635679");
	check_expected_words(1, "ori %r3, %r3, 0x1234FFFFFFFF8000@highesta", "60631235");
	check_expected_words(1, "lwz %r3, 0x12345678@l(%r4)", "80645678");
	check_rejected(1, "addis %r3, %r4, 0x123456789@ha");
	check_rejected(1, "addis %r3, %r4, 0x123456789@h");
	check_rejected(1, "addis %r3, %r4, 0xFFFF8000@ha");
	check_rejected(1, "addis %r3, %r4, 0x100000000@h");
	check_expected_words(1, "addis %r3, %r4, 0xFFFF7FFF@ha", "3C64FFFF");
	check_expected_words(1, "lis %r3, -2147483648@h", "3C608000");
	check_rejected(1, "lis %r3, -2147549184@h");
	check_expected_words(1, "addis %r3, %r4, 0xFFFFFFFF@h", "3C64FFFF");

	/* Registers in every operand position: the largest numbers. */
	check_expected_words(1, "add %r31, %r30, %r29", "7FFEEA14");
}

/*
 * Checks the words of the 32-bit mode: the common table, with the doubleword instructions refused.
 */
static void
test_enc_vectors_32(void)
{
	/* The tables. */
	run_vectors(0);

	/* A register may be written as its number, a CR field with or without the percent sign. */
	check_expected_words(0, "addi 3, 4, 5", "38640005");
	check_expected_words(0, "lwz 3, 8(1)", "80610008");
	check_expected_words(0, "fadd 1, 2, 3", "FC22182A");
	check_expected_words(0, "cmpwi cr1, 3, 5", "2C830005");
	check_expected_words(0, "stwx 3, 4, 5", "7C64292E");
	check_expected_words(0, "mtcrf 255, 3", "7C6FF120");
	check_expected_words(0, "lwz %r3, 4*2(%r1)", "80610008");
	check_expected_words(0, ".set N, 12\nlwz %r3, N(%r1)", "8061000C");

	/* Constants cut to a half by a modifier. */
	check_expected_words(0, "addis %r3, %r4, 0x12345678@ha", "3C641234");
	check_expected_words(0, "addis %r3, %r4, 0x12348000@ha", "3C641235");
	check_expected_words(0, "addi %r3, %r4, 0x12345678@l", "38645678");
	check_expected_words(0, "addis %r3, %r4, 0xFFFF8000@ha", "3C640000");
	check_expected_words(0, "lis %r3, 0x87654321@h", "3C608765");
	check_expected_words(0, "lis %r3, 0x123456789@h", "3C602345");
	check_expected_words(0, "lis %r3, -1@ha", "3C600000");

	/* The 64-bit instructions and modifiers are not in this mode. */
	check_rejected(0, "ld %r3, 8(%r4)");
	check_rejected(0, "lis %r3, 0x123456789ABCDEF0@higher");
}

/*
 * The half-word relocation types a PC-relative difference of labels takes, one for each half modifier, in the 32-bit and 64-bit numbering.
 */
static const uint32_t rel16_types[2][4] = {
	{ ZC_R_PPC_REL16, ZC_R_PPC_REL16_LO, ZC_R_PPC_REL16_HI, ZC_R_PPC_REL16_HA },
	{ ZC_R_PPC64_REL16, ZC_R_PPC64_REL16_LO, ZC_R_PPC64_REL16_HI, ZC_R_PPC64_REL16_HA }
};

/*
 * Checks that a 16-bit field is the halfword at offset 2 and a branch field the whole word at offset 0.
 *
 * The encoder alone is called with parsed operands; the word keeps every
 * other field and leaves the field zero.  The types follow the relocation
 * tables of the two modes.
 */
static void
test_enc_half16_place(void)
{
	struct ppc_asm_inst inst;
	struct ppc_asm_operand displacement;
	struct ppc_encoded encoded;
	const char *message;
	enum ppc_mode mode;
	unsigned index;
	unsigned modifier_index;
	int status;
	static const unsigned half_modifiers[4] = { 0, PPC_MOD_L, PPC_MOD_H, PPC_MOD_HA };

	/* Each mode in turn. */
	for (index = 0;
	     index < 2;
	     index++) {
		mode = PPC_MODE_32;
		if (index == 1)
			mode = PPC_MODE_64;

		/* addi with a symbol: the word keeps rD and rA, the immediate is the halfword at offset 2. */
		memset(&inst, 0, sizeof(inst));
		inst.mnemonic = "addi";
		inst.operand_count = 3;
		inst.op[0] = op_gpr(3);
		inst.op[1] = op_gpr(4);
		inst.op[2] = op_symbol(SYM_FOO, 0, 0, 0);
		check_encode_fixup("addi r3,r4,foo", mode, &inst, 0x38640000U, 1, 2, PPC_FIELD_HALF16, ZC_R_PPC_ADDR16, 0);

		/* A constant leaves no fixup. */
		inst.op[2] = op_number(5);
		check_encode_fixup("addi r3,r4,5", mode, &inst, 0x38640005U, 0, 0, PPC_FIELD_NONE, 0, 0);

		/* The high-adjusted half: a modifier changes the type, not the place. */
		inst.mnemonic = "addis";
		inst.op[2] = op_symbol(SYM_FOO, 0, 12, PPC_MOD_HA);
		check_encode_fixup("addis r3,r4,foo+12@ha", mode, &inst, 0x3C640000U, 1, 2, PPC_FIELD_HALF16, ZC_R_PPC_ADDR16_HA, 0);
		CHECK_I64(inst.op[2].expr.value, 12);

		/* A load's displacement is at offset 2 too, and the base register is in the word. */
		memset(&inst, 0, sizeof(inst));
		inst.mnemonic = "lwz";
		inst.operand_count = 2;
		inst.op[0] = op_gpr(3);
		displacement = op_symbol(SYM_FOO, 0, 0, PPC_MOD_GOT);
		inst.op[1] = op_mem(&displacement, 30);
		check_encode_fixup("lwz r3,foo@got(r30)", mode, &inst, 0x807E0000U, 1, 2, PPC_FIELD_HALF16, ZC_R_PPC_GOT16, 0);

		/* A store with an offset of the symbol written as a sum. */
		inst.mnemonic = "stw";
		displacement = op_symbol(SYM_FOO, 0, -4, PPC_MOD_L);
		inst.op[1] = op_mem(&displacement, 1);
		check_encode_fixup("stw r3,foo-4@l(r1)", mode, &inst, 0x90610000U, 1, 2, PPC_FIELD_HALF16, ZC_R_PPC_ADDR16_LO, 0);

		/* A branch to a symbol: the whole word, relative to the place, or absolute. */
		memset(&inst, 0, sizeof(inst));
		inst.mnemonic = "bl";
		inst.operand_count = 1;
		inst.op[0] = op_symbol(SYM_FOO, 0, 0, 0);
		check_encode_fixup("bl foo", mode, &inst, 0x48000001U, 1, 0, PPC_FIELD_LOW24, ZC_R_PPC_REL24, 1);
		inst.mnemonic = "ba";
		check_encode_fixup("ba foo", mode, &inst, 0x48000002U, 1, 0, PPC_FIELD_LOW24, ZC_R_PPC_ADDR24, 0);
		inst.mnemonic = "beq";
		check_encode_fixup("beq foo", mode, &inst, 0x41820000U, 1, 0, PPC_FIELD_LOW14, ZC_R_PPC_REL14, 1);
		inst.mnemonic = "bca";
		inst.operand_count = 3;
		inst.op[0] = op_number(12);
		inst.op[1] = op_number(2);
		inst.op[2] = op_symbol(SYM_FOO, 0, 0, 0);
		check_encode_fixup("bca 12,2,foo", mode, &inst, 0x41820002U, 1, 0, PPC_FIELD_LOW14, ZC_R_PPC_ADDR14, 0);

		/* A difference of two labels in a 16-bit field is PC-relative; the half modifier picks the REL16 type. */
		for (modifier_index = 0;
		     modifier_index < 4;
		     modifier_index++) {
			memset(&inst, 0, sizeof(inst));
			inst.mnemonic = "addis";
			inst.operand_count = 3;
			inst.op[0] = op_gpr(2);
			inst.op[1] = op_gpr(2);
			inst.op[2] = op_symbol(SYM_FOO, SYM_BAR, 0, half_modifiers[modifier_index]);
			check_encode_fixup("addis r2,r2,(foo-bar)@mod", mode, &inst, 0x3C420000U, 1, 2, PPC_FIELD_HALF16, rel16_types[index][modifier_index], 1);
		}

		/* Another modifier on a difference of labels has no type. */
		inst.op[2] = op_symbol(SYM_FOO, SYM_BAR, 0, PPC_MOD_GOT);
		message = NULL;
		status = ppc_encode(&inst, mode, &encoded, &message);
		check_count++;
		if (status == 0 || message == NULL) {
			check_fail(__FILE__, __LINE__, "a difference of labels with @got was accepted");
		}
	}

	/* The DS forms (64-bit mode): the halfword is still at offset 2, with the types of its own. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "ld";
	inst.operand_count = 2;
	inst.op[0] = op_gpr(3);
	displacement = op_symbol(SYM_FOO, 0, 0, 0);
	inst.op[1] = op_mem(&displacement, 4);
	check_encode_fixup("ld r3,foo(r4)", PPC_MODE_64, &inst, 0xE8640000U, 1, 2, PPC_FIELD_HALF16DS, ZC_R_PPC64_ADDR16_DS, 0);
	displacement = op_symbol(SYM_FOO, 0, 0, PPC_MOD_TOC_L);
	inst.op[1] = op_mem(&displacement, 3);
	check_encode_fixup("ld r3,foo@toc@l(r3)", PPC_MODE_64, &inst, 0xE8630000U, 1, 2, PPC_FIELD_HALF16DS, ZC_R_PPC64_TOC16_LO_DS, 0);
	inst.mnemonic = "std";
	displacement = op_symbol(SYM_FOO, 0, 8, PPC_MOD_GOT_L);
	inst.op[1] = op_mem(&displacement, 3);
	check_encode_fixup("std r3,foo+8@got@l(r3)", PPC_MODE_64, &inst, 0xF8630000U, 1, 2, PPC_FIELD_HALF16DS, ZC_R_PPC64_GOT16_LO_DS, 0);

	/* A difference of labels has no DS-form type, and a constant branch target takes no modifier. */
	inst.mnemonic = "ld";
	inst.operand_count = 2;
	inst.op[0] = op_gpr(3);
	displacement = op_symbol(SYM_FOO, SYM_BAR, 0, 0);
	inst.op[1] = op_mem(&displacement, 4);
	message = NULL;
	status = ppc_encode(&inst, PPC_MODE_64, &encoded, &message);
	check_count++;
	if (status == 0 || message == NULL)
		check_fail(__FILE__, __LINE__, "ld with a difference of labels was accepted");
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "bl";
	inst.operand_count = 1;
	inst.op[0] = op_number(8);
	inst.op[0].expr.modifier = PPC_MOD_PLT;
	message = NULL;
	status = ppc_encode(&inst, PPC_MODE_64, &encoded, &message);
	check_count++;
	if (status == 0 || message == NULL)
		check_fail(__FILE__, __LINE__, "bl 8@plt was accepted");
	inst.op[0] = op_symbol(SYM_FOO, SYM_BAR, 0, 0);
	message = NULL;
	status = ppc_encode(&inst, PPC_MODE_64, &encoded, &message);
	check_count++;
	if (status == 0 || message == NULL)
		check_fail(__FILE__, __LINE__, "bl with a difference of labels was accepted");
	CHECK_U64(inst.op[0].expr.minus_symbol, SYM_BAR);

	/* The table-relative types are 64-bit only. */
	inst.mnemonic = "addis";
	inst.operand_count = 3;
	inst.op[0] = op_gpr(3);
	inst.op[1] = op_gpr(2);
	inst.op[2] = op_symbol(SYM_FOO, 0, 0, PPC_MOD_TOC_HA);
	check_encode_fixup("addis r3,r2,foo@toc@ha", PPC_MODE_64, &inst, 0x3C620000U, 1, 2, PPC_FIELD_HALF16, ZC_R_PPC64_TOC16_HA, 0);
	message = NULL;
	status = ppc_encode(&inst, PPC_MODE_32, &encoded, &message);
	check_count++;
	if (status == 0 || message == NULL)
		check_fail(__FILE__, __LINE__, "@toc@ha was accepted in the 32-bit mode");
}
/*
 * Checks every modifier's relocation type and addend, and the names the assembler core asks the hook about.
 */
static void
test_enc_modifiers(void)
{
	unsigned index;
	static const char *const names[] = { "l", "h", "ha", "higher", "highera", "highest", "highesta", "got", "toc", "plt", "localentry" };
	static const unsigned numbers[] = {
		PPC_MOD_L, PPC_MOD_H, PPC_MOD_HA, PPC_MOD_HIGHER, PPC_MOD_HIGHERA, PPC_MOD_HIGHEST, PPC_MOD_HIGHESTA,
		PPC_MOD_GOT, PPC_MOD_TOC, PPC_MOD_PLT, PPC_MOD_LOCALENTRY
	};

	/* The relocation rows: type, place and addend of each modifier in each mode. */
	for (index = 0;
	     index < ZC_COUNTOF(ppc_reloc_vectors);
	     index++)
		check_one_reloc(&ppc_reloc_vectors[index]);

	/* The names after '@' map to the numbers of the header, without regard to case; the combined names are not names. */
	for (index = 0;
	     index < ZC_COUNTOF(names);
	     index++)
		CHECK_U64(ppc_as_modifier(names[index]), numbers[index]);
	CHECK_U64(ppc_as_modifier("HA"), PPC_MOD_HA);
	CHECK_U64(ppc_as_modifier("Toc"), PPC_MOD_TOC);
	CHECK_U64(ppc_as_modifier("got@l"), 0);
	CHECK_U64(ppc_as_modifier(""), 0);
	CHECK_U64(ppc_as_modifier("lo"), 0);
	CHECK_U64(ppc_as_modifier("hi"), 0);
	CHECK_U64(ppc_as_modifier("tprel"), PPC_MOD_TPREL);
	CHECK_U64(ppc_as_modifier("tls"), PPC_MOD_TLS);
	CHECK_U64(ppc_as_modifier("tlsgd"), PPC_MOD_TLSGD);
	CHECK_U64(ppc_as_modifier("tprel@l"), 0);
	CHECK_U64(ppc_as_modifier("dtprel"), 0);
	CHECK_U64(ppc_as_modifier("hab"), 0);

	/* The idioms of the start files: the TOC or GOT pointer from the place of a bcl, the frame set-up, and the calls. */
	check_idiom(1, "bcl 20, 31, 1f\n1: mflr %r2\naddis %r2, %r2, (.TOC.-1b)@ha\naddi %r2, %r2, (.TOC.-1b)@l\nmr %r9, %r1\nld %r29, 0(%r9)\naddi %r30, %r9, 8\nsldi %r31, %r29, 3\nadd %r31, %r30, %r31\nclrrdi %r1, %r1, 4\nli %r0, 0\nstdu %r0, -32(%r1)\nmtlr %r0\nbl __libc_init\nnop\nbl exit\nnop\n2: trap\nb 2b", 19 * 4, 4);
	check_idiom(0, "mr %r9, %r1\nlwz %r27, 0(%r9)\nslwi %r29, %r27, 2\nclrrwi %r1, %r1, 4\nstwu %r0, -16(%r1)\nbcl 20, 31, 1f\n1: mflr %r30\naddis %r30, %r30, _GLOBAL_OFFSET_TABLE_-1b@ha\naddi %r30, %r30, _GLOBAL_OFFSET_TABLE_-1b@l\nbl __libc_init@plt\nbl main@plt\n2: trap\nb 2b", 13 * 4, 4);
	check_idiom(1, "__syscall6:\nmr %r0, %r3\nmr %r3, %r4\nsc\nblr\ncmpdi %r3, 0\nbne 1f\nstd %r0, 16(%r1)\n1: lwz %r3, 0(%r1)\nld %r4, 8(%r1)\nmtctr %r29\nbctrl", 11 * 4, 0);

	/* The numbers are the ones the header lists, in its order. */
	CHECK_U64(PPC_MOD_L, 1);
	CHECK_U64(PPC_MOD_LOCALENTRY, 17);
	CHECK_U64(PPC_MOD_TPREL, 18);
	CHECK_U64(PPC_MOD_TLSGD, 29);
}

/*
 * Checks the fixup writer: every case of the table, the field writer on its own, and the branch ranges through the assembler.
 */
static void
test_enc_apply_fixup(void)
{
	struct as_ctx ctx;
	struct zc_diag diag;
	struct as_fixup fixup;
	unsigned char place[8];
	unsigned char before[8];
	unsigned char expected[8];
	size_t before_length;
	size_t expected_length;
	unsigned index;
	unsigned count;
	const char *message;
	char text[TEXT_SIZE];
	int status;
	int mode64;

	/* The fixup writer is called through the operation table, with a context that only holds the diagnostic sink. */
	open_diagnostic_stream();
	zc_diag_init(&diag, "test_ppc_enc", diagnostic_stream);
	memset(&ctx, 0, sizeof(ctx));
	ctx.diag = &diag;
	memset(&fixup, 0, sizeof(fixup));

	/* Each case: the status, and the bytes of the field after a write or the untouched field after a refusal or a relocation. */
	for (index = 0;
	     index < ZC_COUNTOF(fixup_cases);
	     index++) {
		memset(place, 0xAA, sizeof(place));
		before_length = parse_hex(fixup_cases[index].before, before, sizeof(before));
		memcpy(place, before, before_length);
		fixup.reloc_type = fixup_cases[index].type;
		fixup.size = fixup_cases[index].size;
		fixup.pc_relative = fixup_cases[index].pc_relative;
		status = test_ops_64.apply_fixup(&ctx, &fixup, place, fixup_cases[index].value);
		sprintf(text, "type %u size %u value %ld", (unsigned)fixup_cases[index].type, fixup_cases[index].size, (long)fixup_cases[index].value);
		check_count++;
		if (status != fixup_cases[index].status) {
			sprintf(check_message, "[%s] returned %d, expected %d", text, status, fixup_cases[index].status);
			check_fail(__FILE__, __LINE__, check_message);
			continue;
		}
		if (status == 0) {
			memset(expected, 0xAA, sizeof(expected));
			expected_length = parse_hex(fixup_cases[index].after, expected, sizeof(expected));
			check_bytes(text, place, sizeof(place), expected, sizeof(expected));
			CHECK(expected_length <= sizeof(expected));
		} else {
			memset(expected, 0xAA, sizeof(expected));
			memcpy(expected, before, before_length);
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

	/* The field writer on its own: shapes, ranges and what it keeps. */
	message = NULL;
	memset(place, 0xAA, sizeof(place));
	CHECK_I64(ppc_field_put(place, PPC_FIELD_WORD32, 0x01020304U, &message), 0);
	CHECK_U64(place[0], 1);
	CHECK_U64(place[3], 4);
	CHECK_U64(place[4], 0xAA);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_DWORD64, 0x0102030405060708U, &message), 0);
	CHECK_U64(place[0], 1);
	CHECK_U64(place[7], 8);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_HALF16, 0xFFFFU, &message), 0);
	CHECK_U64(place[0], 0xFF);
	CHECK_U64(place[1], 0xFF);
	CHECK_U64(place[2], 3);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_HALF16, 0x10000U, &message), -1);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_HALF16, (uint64_t)(int64_t)-32769, &message), -1);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_HALF16, (uint64_t)(int64_t)-32768, &message), 0);
	CHECK_U64(place[0], 0x80);
	CHECK_U64(place[1], 0);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_NONE, 0, &message), -1);
	CHECK(message != NULL);

	/* The edges of each shape: the lowest and highest value that fits, and one past. */
	CHECK_I64(ppc_field_put(place, PPC_FIELD_WORD32, (uint64_t)(int64_t)-2147483647, &message), 0);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_WORD32, (uint64_t)(-(int64_t)2147483648), &message), 0);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_WORD32, (uint64_t)(-(int64_t)2147483648 - 1), &message), -1);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_WORD32, 4294967295U, &message), 0);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_WORD32, (uint64_t)4294967295U + 1, &message), -1);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_HALF16DS, 0xFFFCU, &message), 0);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_HALF16DS, 0x10000U, &message), -1);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_HALF16DS, (uint64_t)(int64_t)-32768, &message), 0);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_HALF16DS, (uint64_t)(int64_t)-32772, &message), -1);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_LOW24, 33554428U, &message), 0);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_LOW24, 33554432U, &message), -1);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_LOW24, (uint64_t)(int64_t)-33554432, &message), 0);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_LOW24, (uint64_t)(int64_t)-33554436, &message), -1);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_LOW14, 32764U, &message), 0);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_LOW14, 32768U, &message), -1);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_LOW14, (uint64_t)(int64_t)-32768, &message), 0);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_LOW14, (uint64_t)(int64_t)-32772, &message), -1);

	/* The DS field keeps its two low bits and wants a multiple of 4. */
	place[0] = 0x00;
	place[1] = 0x03;
	CHECK_I64(ppc_field_put(place, PPC_FIELD_HALF16DS, 0x1234U, &message), 0);
	CHECK_U64(place[0], 0x12);
	CHECK_U64(place[1], 0x37);
	CHECK_I64(ppc_field_put(place, PPC_FIELD_HALF16DS, 0x1235U, &message), -1);

	/* The branch fields keep the opcode and the AA and LK bits. */
	place[0] = 0x48;
	place[1] = 0x00;
	place[2] = 0x00;
	place[3] = 0x03;
	CHECK_I64(ppc_field_put(place, PPC_FIELD_LOW24, 0x100U, &message), 0);
	check_bytes("LOW24 keeps AA and LK", place, 4, (const unsigned char *)"\x48\x00\x01\x03", 4);
	place[0] = 0x41;
	place[1] = 0x82;
	place[2] = 0x00;
	place[3] = 0x01;
	CHECK_I64(ppc_field_put(place, PPC_FIELD_LOW14, 0x100U, &message), 0);
	check_bytes("LOW14 keeps BO, BI and LK", place, 4, (const unsigned char *)"\x41\x82\x01\x01", 4);

	/* The halves of an address, as the relocation notation defines them. */
	CHECK_I64(ppc_lo(0x12345678U), 0x5678);
	CHECK_I64(ppc_lo((uint64_t)(int64_t)-1), 0xFFFF);
	CHECK_I64(ppc_hi(0x12345678U), 0x1234);
	CHECK_I64(ppc_hi((uint64_t)(int64_t)-65536), -1);
	CHECK_I64(ppc_hi(0x0000123400000000U), 0x12340000);
	CHECK_I64(ppc_ha(0x12347FFFU), 0x1234);
	CHECK_I64(ppc_ha(0x12348000U), 0x1235);
	CHECK_I64(ppc_ha((uint64_t)(int64_t)-1), 0);
	CHECK_I64(ppc_ha((uint64_t)(int64_t)-32769), -1);
	CHECK_U64(ppc_higher(0x123456789ABCDEF0U), 0x5678);
	CHECK_U64(ppc_highera(0x12345678FFFF8000U), 0x5679);
	CHECK_U64(ppc_highera(0x123456787FFF7FFFU), 0x5678);
	CHECK_U64(ppc_highest(0x123456789ABCDEF0U), 0x1234);
	CHECK_U64(ppc_highesta(0x1234FFFFFFFF8000U), 0x1235);
	CHECK_U64(ppc_highesta(0xFFFFFFFFFFFF8000U), 0);

	/* Branch ranges through the assembler: bc reaches -32768..+32764 bytes, b reaches -2^25..2^25-4. */
	for (mode64 = 0;
	     mode64 < 2;
	     mode64++) {
		check_range_text(mode64, "bne 1f\n", 32760, "1: nop", 1);
		check_range_text(mode64, "bne 1f\n", 32764, "1: nop", 0);
		check_range_text(mode64, "1: ", 32768, "bne 1b", 1);
		check_range_text(mode64, "1: ", 32772, "bne 1b", 0);
		check_range_text(mode64, "beq %cr1, 1f\n", 32760, "1: nop", 1);
		check_range_text(mode64, "bc 16, 0, 1f\n", 32764, "1: nop", 0);
		check_range_text(mode64, "bcl 20, 31, 1f\n", 32760, "1: nop", 1);
		check_range_text(mode64, "b 1f\n", 1000, "1: nop", 1);
		check_range_text(mode64, "b 1f\n", 2, "1: nop", 0);
	}
	check_range_text(1, "b 1f\n", 33554424, "1: nop", 1);
	check_range_text(1, "b 1f\n", 33554428, "1: nop", 0);
	check_range_text(1, "1: ", 33554432, "b 1b", 1);
	check_range_text(1, "1: ", 33554436, "b 1b", 0);
	check_range_text(0, "bl 1f\n", 33554424, "1: nop", 1);
	check_range_text(0, "bl 1f\n", 33554428, "1: nop", 0);

	/* A branch to a label of the same section is resolved by the assembler: no relocation is left. */
	check_expected_words(1, "foo: nop\nb foo", "60000000 4BFFFFFC");
	check_expected_words(0, "b foo\nnop\nfoo: nop", "48000008 60000000 60000000");
}

/*
 * Checks the refusals: wrong operands, ranges, targets, modifiers, the doubleword instructions in the 32-bit mode, and the messages.
 */
static void
test_enc_errors(void)
{
	struct ppc_asm_inst inst;
	struct ppc_asm_operand displacement;
	struct ppc_encoded encoded;
	const char *message;
	unsigned index;
	int status;

	/* Texts both modes refuse. */
	for (index = 0;
	     index < ZC_COUNTOF(refused_texts);
	     index++) {
		check_rejected(0, refused_texts[index]);
		check_rejected(1, refused_texts[index]);
	}

	/* The doubleword instructions and the 64-bit modifiers: refused in the 32-bit mode, accepted in the 64-bit mode. */
	for (index = 0;
	     index < ZC_COUNTOF(only64_texts);
	     index++) {
		check_rejected(0, only64_texts[index]);
		check_accepted(1, only64_texts[index]);
	}

	/* Texts the 64-bit mode refuses for its own reasons (the DS forms), refused in the 32-bit mode too. */
	for (index = 0;
	     index < ZC_COUNTOF(refused_64_texts);
	     index++) {
		check_rejected(1, refused_64_texts[index]);
		check_rejected(0, refused_64_texts[index]);
	}

	/* The encoder alone says why: a message is always given. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "frobnicate";
	message = NULL;
	status = ppc_encode(&inst, PPC_MODE_64, &encoded, &message);
	CHECK_I64(status, -1);
	CHECK(message != NULL && message[0] != '\0');
	inst.mnemonic = "addi";
	inst.operand_count = 2;
	inst.op[0] = op_gpr(3);
	inst.op[1] = op_gpr(4);
	message = NULL;
	status = ppc_encode(&inst, PPC_MODE_32, &encoded, &message);
	CHECK_I64(status, -1);
	CHECK(message != NULL && message[0] != '\0');
	inst.mnemonic = "ld";
	displacement = op_number(8);
	inst.op[1] = op_mem(&displacement, 4);
	message = NULL;
	status = ppc_encode(&inst, PPC_MODE_32, &encoded, &message);
	CHECK_I64(status, -1);
	CHECK(message != NULL && message[0] != '\0');
}
/*
 * Checks the canonical text the formatter writes.
 */
static void
test_enc_format(void)
{
	struct ppc_asm_inst inst;
	char storage[TEXT_SIZE];
	char text[TEXT_SIZE];
	enum ppc_mode mode;
	size_t length;
	size_t size;
	unsigned index;
	int status;

	/* Each row, in its mode. */
	for (index = 0;
	     index < ZC_COUNTOF(format_rows);
	     index++)
		check_format_row(&format_rows[index]);

	/* Every row: any size that cannot hold the text and its NUL is refused, and the exact size is enough. */
	for (index = 0;
	     index < ZC_COUNTOF(format_rows);
	     index++) {
		build_instruction(format_rows[index].instruction, &inst, storage, sizeof(storage));
		mode = PPC_MODE_32;
		if (format_rows[index].mode64)
			mode = PPC_MODE_64;
		length = strlen(format_rows[index].expected);
		for (size = 0;
		     size <= length;
		     size++) {
			status = ppc_format_inst(&inst, mode, text, size);
			check_count++;
			if (status != -1) {
				sprintf(check_message, "[%s] formatted into %lu bytes, which cannot hold {%s}", format_rows[index].instruction, (unsigned long)size, format_rows[index].expected);
				check_fail(__FILE__, __LINE__, check_message);
			}
		}
		status = ppc_format_inst(&inst, mode, text, length + 1);
		check_count++;
		if (status != 0) {
			sprintf(check_message, "[%s] was refused with the exact size %lu", format_rows[index].instruction, (unsigned long)(length + 1));
			check_fail(__FILE__, __LINE__, check_message);
		}
	}

	/* A text that does not fit is refused, whatever the size. */
	build_instruction("addi r3,r4,i5", &inst, storage, sizeof(storage));
	status = ppc_format_inst(&inst, PPC_MODE_64, text, 0);
	CHECK_I64(status, -1);
	status = ppc_format_inst(&inst, PPC_MODE_64, text, 4);
	CHECK_I64(status, -1);
	status = ppc_format_inst(&inst, PPC_MODE_64, text, 16);
	CHECK_I64(status, -1);
	status = ppc_format_inst(&inst, PPC_MODE_64, text, 17);
	CHECK_I64(status, 0);
	CHECK_STR(text, "addi\t%r3, %r4, 5");

	/* The size of the extended text decides, not the basic one. */
	build_instruction("addi r3,i0,i5", &inst, storage, sizeof(storage));
	status = ppc_format_inst(&inst, PPC_MODE_64, text, 10);
	CHECK_I64(status, 0);
	CHECK_STR(text, "li\t%r3, 5");
	status = ppc_format_inst(&inst, PPC_MODE_64, text, 9);
	CHECK_I64(status, -1);

	/* An instruction that cannot be encoded has no text. */
	build_instruction("ld r3,d8:r4", &inst, storage, sizeof(storage));
	status = ppc_format_inst(&inst, PPC_MODE_32, text, sizeof(text));
	CHECK_I64(status, -1);
	build_instruction("frobnicate r3", &inst, storage, sizeof(storage));
	status = ppc_format_inst(&inst, PPC_MODE_64, text, sizeof(text));
	CHECK_I64(status, -1);
	build_instruction("addi r3,r4,i40000", &inst, storage, sizeof(storage));
	status = ppc_format_inst(&inst, PPC_MODE_64, text, sizeof(text));
	CHECK_I64(status, -1);
}

/*
 * Checks the data relocation hooks, the code padding and the .machine directive.
 */
static void
test_enc_data_and_fill(void)
{
	unsigned char padding[16];
	unsigned index;
	int status;

	/* Each data case in both modes. */
	for (index = 0;
	     index < ZC_COUNTOF(data_reloc_cases);
	     index++) {
		CHECK_U64(p32_as_data_reloc(data_reloc_cases[index].size, data_reloc_cases[index].pc_relative, data_reloc_cases[index].modifier), data_reloc_cases[index].type32);
		CHECK_U64(p64_as_data_reloc(data_reloc_cases[index].size, data_reloc_cases[index].pc_relative, data_reloc_cases[index].modifier), data_reloc_cases[index].type64);
	}

	/* The code padding is the trap word, big endian: tw 31,0,0 = 0x7FE00008. */
	memset(padding, 0xAA, sizeof(padding));
	status = ppc_as_fill_code(padding, 8);
	CHECK_I64(status, 0);
	check_bytes("fill 8", padding, 8, (const unsigned char *)"\x7F\xE0\x00\x08\x7F\xE0\x00\x08", 8);
	CHECK_U64(padding[8], 0xAA);
	status = ppc_as_fill_code(padding, 0);
	CHECK_I64(status, 0);
	status = ppc_as_fill_code(padding, 6);
	CHECK_I64(status, -1);
	status = ppc_as_fill_code(padding, 3);
	CHECK_I64(status, -1);

	/* .machine takes a name or a string and changes nothing; other directives are the core's. */
	check_expected_words(1, ".machine ppc64\nnop", "60000000");
	check_expected_words(1, ".machine \"970\"\nnop", "60000000");
	check_expected_words(0, ".machine ppc\nnop", "60000000");
	check_expected_words(0, ".machine any\n.machine ppc\nli %r3, 1", "38600001");
	check_rejected(0, ".machine");
	check_rejected(0, ".frobnicate 1");

	/* The padding of an aligned code section is the trap word; an explicit fill byte is used as written. */
	check_expected_words(1, "nop\n.balign 16\nnop", "60000000 7FE00008 7FE00008 7FE00008 60000000");
	check_expected_words(1, "nop\n.balign 16, 0x60\nnop", "60000000 60606060 60606060 60606060 60000000");

	/* The hook of a mode that does not have the instruction reports it through the assembler. */
	check_rejected(0, "extsw %r3, %r4");
	check_accepted(1, "extsw %r3, %r4");
}

/*
 * Checks a call that names a thread-local variable: the two relocations, the marker first and the call target second, both at the instruction.
 */
static void
check_tls_call(
	int mode64,
	const char *text,
	uint32_t first_type,
	uint32_t second_type)
{
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	unsigned char expected[4];
	size_t expected_length;
	int status;

	/* The text must assemble to the call word with its field zero. */
	status = assemble_text(mode64, text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		sprintf(check_message, "[%.300s] did not assemble in the %d-bit mode", text, mode64 ? 64 : 32);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}
	expected_length = parse_hex("48000001", expected, sizeof(expected));
	section = text_section(&obj);
	check_bytes(text, section->data.data, section->data.length, expected, expected_length);

	/* Two relocations at offset 0 with no addend. */
	check_count++;
	if (section->relocs.count != 2) {
		sprintf(check_message, "[%.300s] left %lu relocations, expected 2", text, (unsigned long)section->relocs.count);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}

	/* The first marks the argument setup and names the variable. */
	reloc = zc_vec_at(&section->relocs, 0);
	CHECK_U64(reloc->type, first_type);
	CHECK_U64(reloc->offset, 0);
	CHECK_I64(reloc->addend, 0);
	symbol = zc_obj_symbol_at(&obj, reloc->symbol);
	CHECK_STR(symbol->name, "x");

	/* The second is the call and names the function. */
	reloc = zc_vec_at(&section->relocs, 1);
	CHECK_U64(reloc->type, second_type);
	CHECK_U64(reloc->offset, 0);
	CHECK_I64(reloc->addend, 0);
	symbol = zc_obj_symbol_at(&obj, reloc->symbol);
	CHECK_STR(symbol->name, "__tls_get_addr");
	zc_obj_free(&obj);
}

/*
 * Checks the thread-local forms: the call with its two relocations in the order of the table of the ABI, the encoder alone, the thread pointer register, and the texts that must be refused.
 */
static void
test_enc_tls(void)
{
	static const char *const refused[] = {
		"addi %r3, %r3, foo@tls",		/* @tls is a register, not a 16-bit field */
		"add %r3, %r3, foo@tls+4",		/* the register has no offset */
		"add %r3, foo@tls, %r3",		/* only rB is the thread pointer */
		"add %r3, %r3, 5@tls",			/* a number has no thread-local symbol */
		"bl foo(bar)",				/* the argument is a variable with @tlsgd */
		"bl foo(bar@tprel)",			/* any other modifier is refused */
		"bl foo(%r3)",				/* a register is not a variable (and bl takes no base) */
		"bl 8(x@tlsgd)",			/* the call target must be a symbol */
		"beq foo(x@tlsgd)",			/* only b and bl take the argument */
		"bl foo(x@tlsgd",			/* the parenthesis is closed */
		"addi %r3, %r3, foo@tprel@tprel",	/* the modifiers do not combine */
		"addi %r3, %r3, foo@tls@l",
		"addis %r3, %r3, foo@got@tprel@h",	/* no HI type is made for the GOT entry of the thread pointer offset */
		"addis %r3, %r3, foo@got@tlsgd@h",
		"addi %r3, %r3, foo@dtprel",		/* the dynamic offsets are not made */
		"bl foo@tlsgd"				/* @tlsgd belongs in the parentheses */
	};
	static const char *const refused_64[] = {
		"addi %r3, %r3, foo@got@tprel@l",	/* the 64-bit type of the low half is the DS one only */
		"lwz %r3, foo@got@tprel(%r2)",		/* the same: a D-form field has no GOT_TPREL16 in the 64-bit table */
		"addi %r3, %r3, foo@got@tprel",
		"ld %r3, foo@got@tlsgd(%r2)"		/* no DS type for the general-dynamic entry */
	};
	struct ppc_asm_inst inst;
	struct ppc_encoded encoded;
	const char *message;
	unsigned index;
	int status;

	/* The call: the marker for the argument setup comes first, then the call target. */
	check_tls_call(1, "bl __tls_get_addr(x@tlsgd)", ZC_R_PPC64_TLSGD, ZC_R_PPC64_REL24);
	check_tls_call(0, "bl __tls_get_addr(x@tlsgd)", ZC_R_PPC_TLSGD, ZC_R_PPC_REL24);
	check_tls_call(0, "bl __tls_get_addr(x@tlsgd)@plt", ZC_R_PPC_TLSGD, ZC_R_PPC_PLTREL24);

	/* The encoder alone gives the same two fixups in the same order. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "bl";
	inst.operand_count = 1;
	inst.op[0] = op_symbol(2, 0, 0, 0);
	inst.op[0].has_argument = 1;
	inst.op[0].argument = op_symbol(1, 0, 0, PPC_MOD_TLSGD).expr;
	message = "";
	status = ppc_encode(&inst, PPC_MODE_64, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.word, 0x48000001U);
	CHECK_U64(encoded.fixup_count, 2);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_PPC64_TLSGD);
	CHECK_U64(encoded.fixups[0].field, PPC_FIELD_NONE);
	CHECK_U64(encoded.fixups[0].offset, 0);
	CHECK_U64(encoded.fixups[0].expr.symbol, 1);
	CHECK_I64(encoded.fixups[0].pc_relative, 0);
	CHECK_U64(encoded.fixups[1].reloc_type, ZC_R_PPC64_REL24);
	CHECK_U64(encoded.fixups[1].field, PPC_FIELD_LOW24);
	CHECK_U64(encoded.fixups[1].offset, 0);
	CHECK_U64(encoded.fixups[1].expr.symbol, 2);
	CHECK_I64(encoded.fixups[1].pc_relative, 1);

	/* An argument that is not a variable with @tlsgd is refused by the encoder too. */
	inst.op[0].argument.modifier = PPC_MOD_TPREL;
	message = NULL;
	status = ppc_encode(&inst, PPC_MODE_64, &encoded, &message);
	CHECK_I64(status, -1);
	CHECK(message != NULL && message[0] != '\0');

	/* The thread pointer register in the encoder alone: r13 in the 64-bit mode, r2 in the 32-bit mode, with the marker at offset 0 and no field. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "add";
	inst.operand_count = 3;
	inst.op[0] = op_gpr(9);
	inst.op[1] = op_gpr(9);
	inst.op[2] = op_symbol(1, 0, 0, PPC_MOD_TLS);
	check_encode_fixup("add rb=x@tls (64)", PPC_MODE_64, &inst, 0x7D296A14U, 1, 0, PPC_FIELD_NONE, ZC_R_PPC64_TLS, 0);
	check_encode_fixup("add rb=x@tls (32)", PPC_MODE_32, &inst, 0x7D291214U, 1, 0, PPC_FIELD_NONE, ZC_R_PPC_TLS, 0);

	/* The same words through the record form, and no marker when the register is a plain register. */
	inst.mnemonic = "add.";
	check_encode_fixup("add. rb=x@tls (64)", PPC_MODE_64, &inst, 0x7D296A15U, 1, 0, PPC_FIELD_NONE, ZC_R_PPC64_TLS, 0);
	inst.mnemonic = "add";
	inst.op[2] = op_gpr(13);
	check_encode_fixup("add rb=r13", PPC_MODE_64, &inst, 0x7D296A14U, 0, 0, PPC_FIELD_NONE, 0, 0);

	/* The 16-bit halves in the encoder alone name the DS and the D types apart: _LO_DS is a different number from _LO. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "ld";
	inst.operand_count = 2;
	inst.op[0] = op_gpr(9);
	inst.op[1] = op_symbol(1, 0, 0, PPC_MOD_GOT_TPREL_L);
	inst.op[1] = op_mem(&inst.op[1], 9);
	check_encode_fixup("ld x@got@tprel@l(r9)", PPC_MODE_64, &inst, 0xE9290000U, 1, 2, PPC_FIELD_HALF16DS, ZC_R_PPC64_GOT_TPREL16_LO_DS, 0);
	inst.mnemonic = "lwz";
	message = NULL;
	status = ppc_encode(&inst, PPC_MODE_64, &encoded, &message);
	CHECK_I64(status, -1);
	CHECK(message != NULL && message[0] != '\0');
	check_encode_fixup("lwz x@got@tprel@l(r9)", PPC_MODE_32, &inst, 0x81290000U, 1, 2, PPC_FIELD_HALF16, ZC_R_PPC_GOT_TPREL16_LO, 0);
	inst.mnemonic = "ld";
	inst.op[1].expr.modifier = PPC_MOD_TPREL_L;
	check_encode_fixup("ld x@tprel@l(r9)", PPC_MODE_64, &inst, 0xE9290000U, 1, 2, PPC_FIELD_HALF16DS, ZC_R_PPC64_TPREL16_LO_DS, 0);
	inst.mnemonic = "lwz";
	check_encode_fixup("lwz x@tprel@l(r9)", PPC_MODE_64, &inst, 0x81290000U, 1, 2, PPC_FIELD_HALF16, ZC_R_PPC64_TPREL16_LO, 0);

	/* The refused texts. */
	for (index = 0;
	     index < ZC_COUNTOF(refused);
	     index++) {
		check_rejected(0, refused[index]);
		check_rejected(1, refused[index]);
	}
	for (index = 0;
	     index < ZC_COUNTOF(refused_64);
	     index++)
		check_rejected(1, refused_64[index]);

	/* The same text is accepted where the type exists: the 32-bit mode has the plain GOT_TPREL16 for a D-form field. */
	check_accepted(0, "lwz %r3, foo@got@tprel(%r30)");
	check_accepted(0, "addi %r3, %r3, foo@got@tprel@l");

	/* A whole initial-exec and general-dynamic sequence of the 64-bit table assembles, with the relocations in order of the instructions. */
	check_idiom(1, "addis %r9, %r2, x@got@tprel@ha\nld %r9, x@got@tprel@l(%r9)\nadd %r9, %r9, x@tls\naddis %r3, %r2, x@got@tlsgd@ha\naddi %r3, %r3, x@got@tlsgd@l\nbl __tls_get_addr(x@tlsgd)\nnop", 7 * 4, 7);
	check_idiom(0, "addis %r9, %r30, x@got@tprel@ha\nlwz %r9, x@got@tprel@l(%r9)\nadd %r9, %r9, x@tls", 3 * 4, 3);
}

/*
 * Handles ".localentry1 sym" in test_enc_local_entry to set st_other code 1
 * (global and local entries coincide), delegating everything else to ppc_as_directive.
 */
static int
local_entry_code1_directive(
	struct as_ctx *ctx,
	const char *name,
	struct as_lexer *lex)
{
	struct as_token token;
	struct as_symbol *symbol;
	uint32_t id;
	int status;

	/* Sets st_other code 1 when asked, otherwise forwards to the real PowerPC directive handler. */
	if (strcmp(name, "localentry1") == 0) {
		status = as_lex_next(lex, &token);
		if (status != 0 || token.kind != AS_TOK_NAME)
			return -1;
		id = as_symbol_lookup(ctx, token.text, token.length);
		symbol = zc_vec_at(&ctx->symbols, id - 1);
		symbol->other = 0x20;
		return 1;
	}
	return p64_as_target_ops.directive(ctx, name, lex);
}

/*
 * Checks PPC64 local-entry handling: branches to a local function with st_other
 * code >= 2 keep a named REL24/REL14 relocation (same section, another section,
 * forward, backward, nonzero addend), while local entry 0/1, plain labels and
 * non-branch references keep the existing behaviour.
 */
static void
test_enc_local_entry(void)
{
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *text;
	const struct zc_obj_section *other;
	const struct zc_obj_section *data;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	uint32_t word;
	int status;

	/* Forward, backward, conditional, addend and data references to a local function with .localentry 8 (placed after the body). */
	status = assemble_text(1,
		"\t.abiversion 2\n"
		"\t.text\n"
		"caller:\n"
		"\tbl callee\n"
		"\tbeq callee\n"
		"\tbl callee+4\n"
		"\taddis %r3, %r2, callee@toc@ha\n"
		"callee:\n"
		"\taddis %r2, %r12, (.TOC.-callee)@ha\n"
		"\taddi %r2, %r2, (.TOC.-callee)@l\n"
		"\tblr\n"
		"\t.localentry callee, . - callee - 4\n"
		"\tbl callee\n"
		"\t.section .text.other, \"ax\", @progbits\n"
		"other_caller:\n"
		"\tbl callee\n"
		"\t.data\n"
		"ptr:\n"
		"\t.quad callee\n",
		&obj, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);

	text = text_section(&obj);
	other = zc_obj_section_at(&obj, zc_obj_find_section(&obj, ".text.other"));
	data = zc_obj_section_at(&obj, zc_obj_find_section(&obj, ".data"));

	/* .text has 7 relocations: forward bl, forward beq, bl+4, addis@toc@ha, two .TOC. relocs, backward bl. */
	CHECK_U64(text->relocs.count, 7);
	reloc = zc_vec_at(&text->relocs, 0);
	CHECK_U64(reloc->offset, 0);
	CHECK_U64(reloc->type, ZC_R_PPC64_REL24);
	CHECK_I64(reloc->addend, 0);
	symbol = zc_obj_symbol_at(&obj, reloc->symbol);
	CHECK_STR(symbol->name, "callee");
	CHECK_U64(symbol->other, 0x60);

	reloc = zc_vec_at(&text->relocs, 1);
	CHECK_U64(reloc->offset, 4);
	CHECK_U64(reloc->type, ZC_R_PPC64_REL14);
	CHECK_I64(reloc->addend, 0);
	symbol = zc_obj_symbol_at(&obj, reloc->symbol);
	CHECK_STR(symbol->name, "callee");

	reloc = zc_vec_at(&text->relocs, 2);
	CHECK_U64(reloc->offset, 8);
	CHECK_U64(reloc->type, ZC_R_PPC64_REL24);
	CHECK_I64(reloc->addend, 4);
	symbol = zc_obj_symbol_at(&obj, reloc->symbol);
	CHECK_STR(symbol->name, "callee");

	/* The @toc@ha data-like reference still uses the section symbol with callee's offset 0x10. */
	reloc = zc_vec_at(&text->relocs, 3);
	CHECK_U64(reloc->offset, 14);
	CHECK_U64(reloc->type, ZC_R_PPC64_TOC16_HA);
	CHECK_I64(reloc->addend, 16);
	symbol = zc_obj_symbol_at(&obj, reloc->symbol);
	CHECK_U64(symbol->type, ZC_STT_SECTION);

	/* The .TOC. difference relocations keep using .TOC. as before. */
	reloc = zc_vec_at(&text->relocs, 4);
	CHECK_U64(reloc->type, ZC_R_PPC64_REL16_HA);
	symbol = zc_obj_symbol_at(&obj, reloc->symbol);
	CHECK_STR(symbol->name, ".TOC.");

	reloc = zc_vec_at(&text->relocs, 5);
	CHECK_U64(reloc->type, ZC_R_PPC64_REL16_LO);
	symbol = zc_obj_symbol_at(&obj, reloc->symbol);
	CHECK_STR(symbol->name, ".TOC.");

	/* The backward bl to callee also stays a named REL24 relocation. */
	reloc = zc_vec_at(&text->relocs, 6);
	CHECK_U64(reloc->offset, 28);
	CHECK_U64(reloc->type, ZC_R_PPC64_REL24);
	CHECK_I64(reloc->addend, 0);
	symbol = zc_obj_symbol_at(&obj, reloc->symbol);
	CHECK_STR(symbol->name, "callee");

	/* The cross-section bl in .text.other also keeps callee by name. */
	CHECK_U64(other->relocs.count, 1);
	reloc = zc_vec_at(&other->relocs, 0);
	CHECK_U64(reloc->offset, 0);
	CHECK_U64(reloc->type, ZC_R_PPC64_REL24);
	CHECK_I64(reloc->addend, 0);
	symbol = zc_obj_symbol_at(&obj, reloc->symbol);
	CHECK_STR(symbol->name, "callee");

	/* The .quad pointer in .data keeps using the section symbol + offset 0x10. */
	CHECK_U64(data->relocs.count, 1);
	reloc = zc_vec_at(&data->relocs, 0);
	CHECK_U64(reloc->type, ZC_R_PPC64_ADDR64);
	CHECK_I64(reloc->addend, 16);
	symbol = zc_obj_symbol_at(&obj, reloc->symbol);
	CHECK_U64(symbol->type, ZC_STT_SECTION);
	zc_obj_free(&obj);

	/* Local entry 0, local entry 1 (st_other 0x20), and plain labels resolve in-place in the same section. */
	test_ops_64.directive = local_entry_code1_directive;
	status = assemble_text(1,
		"\t.abiversion 2\n"
		"\t.text\n"
		"\tbl f0\n"
		"\tbl f1\n"
		"\tbl plain\n"
		"\tbeq plain\n"
		"f0:\n"
		"\t.localentry f0, 0\n"
		"\tblr\n"
		"f1:\n"
		"\t.localentry1 f1\n"
		"\tblr\n"
		"plain:\n"
		"\tblr\n",
		&obj, &diag);
	test_ops_64.directive = p64_as_target_ops.directive;
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);
	text = text_section(&obj);
	CHECK_U64(text->relocs.count, 0);
	word = ((uint32_t)text->data.data[0] << 24) | ((uint32_t)text->data.data[1] << 16) |
	       ((uint32_t)text->data.data[2] << 8) | (uint32_t)text->data.data[3];
	CHECK_U64(word, 0x48000011U);
	word = ((uint32_t)text->data.data[4] << 24) | ((uint32_t)text->data.data[5] << 16) |
	       ((uint32_t)text->data.data[6] << 8) | (uint32_t)text->data.data[7];
	CHECK_U64(word, 0x48000011U);
	word = ((uint32_t)text->data.data[8] << 24) | ((uint32_t)text->data.data[9] << 16) |
	       ((uint32_t)text->data.data[10] << 8) | (uint32_t)text->data.data[11];
	CHECK_U64(word, 0x48000011U);
	word = ((uint32_t)text->data.data[12] << 24) | ((uint32_t)text->data.data[13] << 16) |
	       ((uint32_t)text->data.data[14] << 8) | (uint32_t)text->data.data[15];
	CHECK_U64(word, 0x4182000CU);
	zc_obj_free(&obj);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* The assembler core's targets and operation tables come first. */
	make_test_ops();

	/* Runs the tests in the order they are written. */
	test_enc_vectors_64();
	test_enc_vectors_32();
	test_enc_half16_place();
	test_enc_modifiers();
	test_enc_apply_fixup();
	test_enc_errors();
	test_enc_format();
	test_enc_data_and_fill();
	test_enc_tls();
	test_enc_local_entry();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ppc_enc");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
