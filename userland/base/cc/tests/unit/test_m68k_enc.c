/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the m68k integer encoder against words worked out by hand from the instruction set reference.
 *
 * The expected words follow the M68000 Family Programmer's Reference Manual (1992): Section 2 (the effective
 * address modes and the brief and full extension words), the instruction pages of Section 4 (the format, size
 * and opmode tables) and the format summary of Section 8.  Each row of a table says how its bytes follow.  The
 * relocation numbers are those of lib/zc_elf.h.  No other assembler's output is used for an expected value.
 *
 * Most tests assemble a line of text and compare the bytes and relocations of the resulting object, which tests
 * the operand parser, the encoder and the fixup hooks together.  The tests of the encoder alone call it with
 * parsed operands built by hand.  The assembler core is given a target of this file's own (a copy of the m68k
 * target description under another name) and an operation table made of the hooks of this encoder.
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
#include "m68k/m68k.h"

/* The longest instruction text or byte string any test builds. */
#define TEXT_SIZE	256

/* The most bytes any test assembles. */
#define BYTES_SIZE	64

/* The size of the line the diagnostics of a failed check are formatted into. */
#define MESSAGE_SIZE	1024

/*
 * One text of assembly and the bytes it assembles to, with how the manual gives them.
 */
struct m68k_vector {
	const char *text;		/* the text of one statement or more, separated by newlines */
	const char *bytes;		/* the expected contents of .text, as hex bytes */
	const char *derivation;		/* how the bytes follow from the manual */
};

/*
 * One relocation an assembly is expected to leave in .text.
 */
struct m68k_expected_reloc {
	uint32_t type;			/* the R_68K_* number */
	uint64_t offset;		/* within .text */
	int64_t addend;
	const char *symbol;		/* the name of the symbol, or NULL when it is not checked */
};

/*
 * One text of assembly with its bytes and the relocations it leaves.
 */
struct m68k_reloc_vector {
	const char *text;
	const char *bytes;
	unsigned reloc_count;
	struct m68k_expected_reloc relocs[2];
	const char *derivation;
};

/*
 * One case of the fixup writer: a relocation type, the size of its field, flags, a value and what is expected.
 */
struct fixup_case {
	uint32_t type;
	unsigned size;
	unsigned flags;
	int64_t value;
	int status;			/* 0 written, -1 refused */
	const char *bytes;		/* the field after a write; ignored otherwise */
};

/*
 * The operation table of the parser tests: its instruction hook only parses the operands of a statement and
 * keeps them, so that the parsed form can be examined.
 */
static struct as_target_ops capture_ops;

/*
 * The operands the last statement of a parser test held, and how many; capture_status is -1 when an operand
 * was refused.  They are replaced by every parser test.
 */
static struct m68k_asm_operand captured[2];
static unsigned captured_count;
static int capture_status;

/*
 * The assembler core's target for these tests: a copy of the m68k target's description under another name.
 * It is filled once by main and lives to the end of the program.
 */
static struct zc_target test_target;

/*
 * The operation table of these tests: the hooks of the m68k encoder over the test target.
 * It is filled once by main and lives to the end of the program.
 */
static struct as_target_ops test_ops;

/*
 * Where the assembler's messages go in the tests: a scratch file nobody reads.
 */
static FILE *diagnostic_stream;

/* The line a failed check names, kept apart so the text it quotes can be long. */
static char check_message[MESSAGE_SIZE];

/*
 * The instructions of the crt0 and the common shapes of compiled code.
 *
 * Values referenced: [M68KPRM] Section 8 (operation words) and Section 2 (extension words).  Each derivation
 * writes the fields of the operation word from the top bit: size, destination register, destination mode,
 * source mode, source register.
 */
static const struct m68k_vector move_vectors[] = {
	{ "move.l %d1,%d2", "24 01", "0010 010 000 000 001: size long (10), destination d2, source d1" },
	{ "move.w %d1,%d2", "34 01", "0011 010 000 000 001: size word is 11" },
	{ "move.b %d1,%d2", "14 01", "0001 010 000 000 001: size byte is 01" },
	{ "move.l %sp,%a2", "24 4F", "movea: 0010 010 001 001 111: destination a2 mode 001, source a7 mode 001" },
	{ "move.l (%a2),%d2", "24 12", "0010 010 000 010 010: source mode 010 register 2" },
	{ "move.l %a4,-(%sp)", "2F 0C", "0010 111 100 001 100: destination register 7 mode 100, source a4" },
	{ "move.l %d0,-(%sp)", "2F 00", "0010 111 100 000 000" },
	{ "move.l 20(%sp),%d0", "20 2F 00 14", "0010 000 000 101 111 then the displacement word 20" },
	{ "move.l 44(%sp),%a0", "20 6F 00 2C", "movea: 0010 000 001 101 111 then 44" },
	{ "move.l #5,%d0", "20 3C 00 00 00 05", "source mode 111 register 100, then the long immediate" },
	{ "move.w #-1,%d3", "36 3C FF FF", "0011 011 000 111 100 then the word immediate" },
	{ "move.b #255,(%a1)", "12 BC 00 FF", "0001 001 010 111 100: a byte immediate is the low byte of a word" },
	{ "move.b #-1,(%a1)", "12 BC 00 FF", "the byte immediate -1 is 0xFF in the low byte" },
	{ "move.l %d0,0x12345678", "23 C0 12 34 56 78", "0010 001 111 000 000: destination register 1 mode 111 (absolute long)" },
	{ "move.l 4096:w,%d1", "22 38 10 00", "0010 001 000 111 000: source absolute short, then the address" },
	{ "move.l 100:l,%d0", "20 39 00 00 00 64", "source mode 111 register 001, the long address" },
	{ "move.l 100,%d0", "20 39 00 00 00 64", "a bare number is an absolute long address" },
	{ "move.l (100+4),%d0", "20 39 00 00 00 68", "a parenthesized expression is an absolute long address" },
	{ "move.l (%a0)+,(%a1)+", "22 D8", "0010 001 011 011 000" },
	{ "move.w -(%a0),-(%a1)", "33 20", "0011 001 100 100 000" },
	{ "move.l 8(%a6),%d0", "20 2E 00 08", "0010 000 000 101 110" },
	{ "move.l (8,%a6),%d0", "20 2E 00 08", "the Motorola form of the same operand" },
	{ "move.l %d0,-4(%a6)", "2D 40 FF FC", "0010 110 101 000 000: destination a6 displacement mode, then -4" },
	{ "move.l (%a1,%a0.w),%d0", "20 31 80 00", "index a0: D/A 1, register 000, word, scale 1: 1 000 0 00 0 00000000" },
	{ "move.l (%a0,%d1.l*4),%d2", "24 30 1C 00", "source 110 000; brief word: d1 (001), long (1), scale 4 (10), displacement 0: 0 001 1 10 0 00000000" },
	{ "move.l (%a0,%d1.w),%d0", "20 30 10 00", "a scale left out is 1: 0 001 0 00 0 00000000" },
	{ "move.l (%a0,%d1.w*2),%d0", "20 30 12 00", "word index, scale 2 (01): 0 001 0 01 0 00000000" },
	{ "move.l (127,%a0,%d0.w),%d0", "20 30 00 7F", "the largest brief displacement" },
	{ "move.l (-128,%a0,%d0.w),%d0", "20 30 00 80", "the smallest brief displacement" },
	{ "move.l (128,%a0,%d0.w),%d0", "20 30 01 20 00 80", "full word: bit 8, BD size 10 (0x20); then the base displacement" },
	{ "move.l (4660,%a0,%d1.l*2),%d0", "20 30 1B 20 12 34", "full word 0 001 1 01 1 0 0 10 0 000 = 0x1B20, base displacement 0x1234" },
	{ "move.l (70000,%a0,%d1.w),%d0", "20 30 11 30 00 01 11 70", "BD size 11 (0x30): a 32-bit base displacement 0x00011170" },
	{ "move.l (32767,%a0,%d1.w),%d0", "20 30 11 20 7F FF", "the largest word base displacement: BD size 10" },
	{ "move.l (32768,%a0,%d1.w),%d0", "20 30 11 30 00 00 80 00", "one more is a long base displacement" },
	{ "move.l (-32768,%a0,%d1.w),%d0", "20 30 11 20 80 00", "the smallest word base displacement" },
	{ "move.l (-32769,%a0,%d1.w),%d0", "20 30 11 30 FF FF 7F FF", "one less is a long base displacement" },
	{ "move.l (-2147483648,%a0,%d1.w),%d0", "20 30 11 30 80 00 00 00", "the smallest long base displacement" },
	{ "move.l (4294967295,%a0,%d1.w),%d0", "20 30 11 30 FF FF FF FF", "an unsigned long base displacement" },
	{ "move.l (-200,%a1,%a2.w),%d0", "20 31 A1 20 FF 38", "index a2: D/A 1, register 010; displacement -200 is 0xFF38" },
	{ "move.l (4,%pc,%d1.l),%d0", "20 3B 18 04", "0010 000 000 111 011, brief word d1 long displacement 4" },
	{ "move.l 6(%pc),%d0", "20 3A 00 06", "source mode 111 register 010, then the displacement" },
	{ "move.l (%pc),%d0", "20 3A 00 00", "(pc) is a displacement of 0" },
	{ "move.l (%a0)+,%d1", "22 18", "0010 001 000 011 000: destination d1, source mode 011 register 0" },
	{ "movea.l %d0,%a1", "22 40", "0010 001 001 000 000" },
	{ "movea.w (%a0),%a2", "34 50", "0011 010 001 010 000" },
	{ "movea.l #4096,%a3", "26 7C 00 00 10 00", "0010 011 001 111 100, then the long immediate" },
	{ "moveq #80,%d0", "70 50", "0111 000 0 01010000" },
	{ "moveq #-1,%d7", "7E FF", "0111 111 0 11111111" },
	{ "moveq #0,%d3", "76 00", "0111 011 0 00000000" },
	{ "moveq #127,%d1", "72 7F", "0111 001 0 01111111" },
	{ "moveq #-128,%d2", "74 80", "0111 010 0 10000000" }
};

/*
 * The address instructions: lea and pea take a control mode.
 */
static const struct m68k_vector address_vectors[] = {
	{ "lea 4(%a3,%d2.l*4),%a4", "49 F3 2C 04", "0100 100 111 110 011; brief word d2 long scale 4 displacement 4: 0 010 1 10 0 00000100" },
	{ "lea 4(%a2),%a3", "47 EA 00 04", "0100 011 111 101 010" },
	{ "lea 12(%sp),%sp", "4F EF 00 0C", "0100 111 111 101 111" },
	{ "lea (8,%a0),%a1", "43 E8 00 08", "0100 001 111 101 000" },
	{ "lea (%a0),%a1", "43 D0", "0100 001 111 010 000" },
	{ "lea 0x1000:w,%a0", "41 F8 10 00", "0100 000 111 111 000 then the short address" },
	{ "lea 0x12345678,%a2", "45 F9 12 34 56 78", "0100 010 111 111 001 then the long address" },
	{ "lea 8(%pc),%a0", "41 FA 00 08", "0100 000 111 111 010" },
	{ "lea (8,%pc,%d3.w),%a0", "41 FB 30 08", "0100 000 111 111 011; brief word d3 word displacement 8: 0 011 0 00 0 00001000" },
	{ "pea (%a0)", "48 50", "0100 1000 01 010 000" },
	{ "pea 4(%a6)", "48 6E 00 04", "0100 1000 01 101 110" },
	{ "pea 0x100", "48 79 00 00 01 00", "0100 1000 01 111 001" },
	{ "pea.l (%a1)", "48 51", "pea takes the long suffix" },
	{ "lea.l (%a1),%a2", "45 D1", "lea takes the long suffix" }
};

/*
 * The one-operand instructions with a size: clr, neg, negx, not and tst, over the addressing modes.
 *
 * Values referenced: [M68KPRM] CLR 0100 0010 ss, NEG 0100 0100 ss, NEGX 0100 0000 ss, NOT 0100 0110 ss,
 * TST 0100 1010 ss (ss 00 byte, 01 word, 10 long) and the effective address in bits 5-0.
 */
static const struct m68k_vector unary_vectors[] = {
	{ "clr.l %d0", "42 80", "0100 0010 10 000 000" },
	{ "clr.w (%a0)", "42 50", "0100 0010 01 010 000" },
	{ "clr.b -(%sp)", "42 27", "0100 0010 00 100 111" },
	{ "clr.l 8(%a1)", "42 A9 00 08", "0100 0010 10 101 001" },
	{ "clr.l (%a2)+", "42 9A", "0100 0010 10 011 010" },
	{ "clr.l 0x1000:w", "42 B8 10 00", "0100 0010 10 111 000" },
	{ "clr.l 0x12345678:l", "42 B9 12 34 56 78", "0100 0010 10 111 001" },
	{ "neg.l %d1", "44 81", "0100 0100 10 000 001" },
	{ "negx.w %d2", "40 42", "0100 0000 01 000 010" },
	{ "not.b %d3", "46 03", "0100 0110 00 000 011" },
	{ "not.l (%a0)+", "46 98", "0100 0110 10 011 000" },
	{ "tst.l %d0", "4A 80", "0100 1010 10 000 000" },
	{ "tst.w %a2", "4A 4A", "an address register is allowed for a word: mode 001 register 2" },
	{ "tst.l %a7", "4A 8F", "0100 1010 10 001 111" },
	{ "tst.b 5(%a1)", "4A 29 00 05", "0100 1010 00 101 001" },
	{ "tst.l #5", "4A BC 00 00 00 05", "a long immediate: 0100 1010 10 111 100" },
	{ "tst.w 6(%pc)", "4A 7A 00 06", "0100 1010 01 111 010" },
	{ "tst.w (4,%pc,%d1.w)", "4A 7B 10 04", "0100 1010 01 111 011, brief word d1 word displacement 4" },
	{ "tst.b %d4", "4A 04", "0100 1010 00 000 100" }
};

/*
 * The two-operand arithmetic and logic instructions.
 *
 * Values referenced: [M68KPRM] ADD 1101, SUB 1001, AND 1100, OR 1000, CMP 1011, EOR 1011 in bits 15-12;
 * bits 11-9 the data register; bits 8-6 the opmode (000, 001, 010 = byte, word, long into the data register;
 * 100, 101, 110 = the data register into the effective address); bits 5-0 the effective address.
 */
static const struct m68k_vector arith_vectors[] = {
	{ "add.l %d1,%d0", "D0 81", "1101 000 010 000 001" },
	{ "add.w %d1,%d0", "D0 41", "1101 000 001 000 001" },
	{ "add.b %d1,%d2", "D4 01", "1101 010 000 000 001" },
	{ "add.l %d0,(%a1)", "D1 91", "1101 000 110 010 001: the data register is the source, opmode 110" },
	{ "add.l %a0,%d1", "D2 88", "1101 001 010 001 000: an address register source" },
	{ "add.l #5,%d0", "D0 BC 00 00 00 05", "1101 000 010 111 100 then the long immediate" },
	{ "add.l 8(%a0),%d3", "D6 A8 00 08", "1101 011 010 101 000" },
	{ "add.l %d1,%a0", "D1 C1", "adda: 1101 000 111 000 001" },
	{ "adda.w %d0,%a1", "D2 C0", "1101 001 011 000 000" },
	{ "adda.l #4,%a2", "D5 FC 00 00 00 04", "1101 010 111 111 100 then the long immediate" },
	{ "adda.l %a1,%sp", "DF C9", "1101 111 111 001 001" },
	{ "sub.l %d1,%d0", "90 81", "1001 000 010 000 001" },
	{ "sub.l %d3,-(%a0)", "97 A0", "1001 011 110 100 000" },
	{ "sub.w 2(%a1),%d4", "98 69 00 02", "1001 100 001 101 001" },
	{ "suba.l %d0,%a0", "91 C0", "1001 000 111 000 000" },
	{ "suba.l #8,%sp", "9F FC 00 00 00 08", "1001 111 111 111 100" },
	{ "sub.l #8,%sp", "9F FC 00 00 00 08", "an address register destination is suba" },
	{ "and.l %d1,%d0", "C0 81", "1100 000 010 000 001" },
	{ "and.l #255,%d2", "C4 BC 00 00 00 FF", "1100 010 010 111 100" },
	{ "and.w %d0,(%a1)", "C1 51", "1100 000 101 010 001: opmode 101" },
	{ "and.b (%a0)+,%d7", "CE 18", "1100 111 000 011 000" },
	{ "or.l %d1,%d0", "80 81", "1000 000 010 000 001" },
	{ "or.b %d2,4(%a0)", "85 28 00 04", "1000 010 100 101 000" },
	{ "or.w #1,%d3", "86 7C 00 01", "1000 011 001 111 100" },
	{ "eor.l %d1,%d0", "B3 80", "1011 001 110 000 000: opmode 110, the source register in bits 11-9" },
	{ "eor.b %d2,(%a0)", "B5 10", "1011 010 100 010 000" },
	{ "eor.w %d3,%d4", "B7 44", "1011 011 101 000 100" },
	{ "cmp.l %d1,%d0", "B0 81", "1011 000 010 000 001" },
	{ "cmp.w (%a0),%d2", "B4 50", "1011 010 001 010 000" },
	{ "cmp.l %a0,%d1", "B2 88", "1011 001 010 001 000" },
	{ "cmp.b #3,%d1", "B2 3C 00 03", "1011 001 000 111 100" },
	{ "cmp.l %d0,%a1", "B3 C0", "cmpa: 1011 001 111 000 000" },
	{ "cmpa.w #1,%a0", "B0 FC 00 01", "1011 000 011 111 100" },
	{ "cmpa.l %a1,%a2", "B5 C9", "1011 010 111 001 001" }
};

/*
 * The immediate instructions, the quick forms, and the extended forms.
 *
 * Values referenced: [M68KPRM] ORI 0000 0000, ANDI 0000 0010, SUBI 0000 0100, ADDI 0000 0110, EORI 0000 1010,
 * CMPI 0000 1100 in bits 15-8 and the size in bits 7-6; ADDQ 0101 ddd0, SUBQ 0101 ddd1 with the size in bits
 * 7-6 (data 1 to 7 as is and 8 as 0); ADDX 1101 ddd1 ss00 mrrr, SUBX 1001 ddd1 ss00 mrrr.
 */
static const struct m68k_vector immediate_vectors[] = {
	{ "addi.l #1000,%d0", "06 80 00 00 03 E8", "0000 0110 10 000 000, then 1000 = 0x3E8 as a long" },
	{ "addi.w #5,(%a0)", "06 50 00 05", "0000 0110 01 010 000" },
	{ "addi.b #-1,%d1", "06 01 00 FF", "0000 0110 00 000 001, the byte in the low byte of a word" },
	{ "subi.l #4,%d2", "04 82 00 00 00 04", "0000 0100 10 000 010" },
	{ "andi.w #0xff00,%d0", "02 40 FF 00", "0000 0010 01 000 000" },
	{ "andi.w #-256,%d0", "02 40 FF 00", "the same word immediate" },
	{ "ori.l #1,%d0", "00 80 00 00 00 01", "0000 0000 10 000 000" },
	{ "eori.b #0x55,%d7", "0A 07 00 55", "0000 1010 00 000 111" },
	{ "cmpi.l #10,%d1", "0C 81 00 00 00 0A", "0000 1100 10 000 001" },
	{ "cmpi.b #3,(%a2)", "0C 12 00 03", "0000 1100 00 010 010" },
	{ "cmpi.w #7,8(%pc)", "0C 7A 00 07 00 08", "0000 1100 01 111 010, the immediate, then the displacement" },
	{ "cmpi.l #-1,4(%a0)", "0C A8 FF FF FF FF 00 04", "the immediate comes before the displacement" },
	{ "addi.l #1,(8,%a0,%d1.l)", "06 B0 00 00 00 01 18 08", "the immediate, then the brief word" },
	{ "addq.l #1,%d0", "52 80", "0101 001 0 10 000 000" },
	{ "addq.l #8,%sp", "50 8F", "0101 000 0 10 001 111: data 8 is 0" },
	{ "addq.w #3,%a1", "56 49", "0101 011 0 01 001 001: an address register as a word" },
	{ "addq.b #2,(%a0)", "54 10", "0101 010 0 00 010 000" },
	{ "subq.l #4,%sp", "59 8F", "0101 100 1 10 001 111" },
	{ "subq.w #1,%d3", "53 43", "0101 001 1 01 000 011" },
	{ "subq.l #8,%d0", "51 80", "0101 000 1 10 000 000" },
	{ "addx.l %d1,%d2", "D5 81", "1101 010 1 10 00 0 001: source d1, destination d2" },
	{ "addx.l -(%a1),-(%a2)", "D5 89", "1101 010 1 10 00 1 001: memory to memory" },
	{ "subx.w %d0,%d1", "93 40", "1001 001 1 01 00 0 000" },
	{ "subx.b -(%a0),-(%a7)", "9F 08", "1001 111 1 00 00 1 000" }
};

/*
 * Multiply and divide: the word forms, then the long forms with their extension word.
 *
 * Values referenced: [M68KPRM] MULS 1100 ddd 111 ea, MULU 1100 ddd 011 ea, DIVS 1000 ddd 111 ea, DIVU
 * 1000 ddd 011 ea; the long forms are 0100 1100 00 ea (multiply) and 0100 1100 01 ea (divide) followed
 * by 0 Dl/Dq 0/1(signed) 0/1(64-bit) 000000 0 Dh/Dr.
 */
static const struct m68k_vector muldiv_vectors[] = {
	{ "muls.w %d1,%d0", "C1 C1", "1100 000 111 000 001" },
	{ "muls %d1,%d0", "C1 C1", "a missing suffix is the word form" },
	{ "mulu.w (%a0),%d3", "C6 D0", "1100 011 011 010 000" },
	{ "divs.w #10,%d2", "85 FC 00 0A", "1000 010 111 111 100 then the word immediate" },
	{ "divu.w %d1,%d0", "80 C1", "1000 000 011 000 001" },
	{ "muls.l %d1,%d0", "4C 01 08 00", "0100 1100 00 000 001; extension: Dl 0, signed 0x0800" },
	{ "mulu.l %d1,%d2", "4C 01 20 00", "extension: Dl 2 in bits 14-12, unsigned" },
	{ "muls.l (%a0),%d3:%d4", "4C 10 4C 03", "extension: Dl 4 (0x4000), signed (0x0800), 64-bit (0x0400), Dh 3: 0x4C03" },
	{ "mulu.l %d0,%d1:%d2", "4C 00 24 01", "extension: Dl 2 (0x2000), 64-bit (0x0400), Dh 1" },
	{ "muls.l 4(%a1),%d7", "4C 29 78 00 00 04", "0100 1100 00 101 001; extension Dl 7 signed: 0x7800; the displacement after it" },
	{ "divs.l %d1,%d0", "4C 41 08 00", "0100 1100 01 000 001; extension: Dq 0, signed, 32-bit, Dr = Dq" },
	{ "divu.l %d2,%d3", "4C 42 30 03", "extension: Dq 3 (0x3000), unsigned, Dr 3" },
	{ "divsl.l %d1,%d2:%d0", "4C 41 08 02", "extension: Dq 0, signed, 32-bit, Dr 2: the remainder register is written first" },
	{ "divul.l (%a0),%d1:%d2", "4C 50 20 01", "extension: Dq 2 (0x2000), unsigned, Dr 1" },
	{ "divs.l %d5,%d6:%d7", "4C 45 7C 06", "64/32: Dq 7 (0x7000), signed (0x0800), 64-bit (0x0400), Dr 6" },
	{ "divu.l #100,%d0", "4C 7C 00 00 00 00 00 64", "0100 1100 01 111 100, extension 0x0000, the long immediate" },
	{ "divsl.l #3,%d1:%d0", "4C 7C 08 01 00 00 00 03", "the extension word comes before the immediate" }
};

/*
 * The shifts: register forms with a count or a count register, and the one-bit memory forms.
 *
 * Values referenced: [M68KPRM] ASL, ASR, LSL, LSR: register form 1110 ccc d ss i 0t rrr (d 1 for left,
 * ss size, i 1 when the count is in a register, t 0 arithmetic and 1 logical); memory form 1110 0tt d 11 ea.
 */
static const struct m68k_vector shift_vectors[] = {
	{ "lsl.l #2,%d0", "E5 88", "1110 010 1 10 0 01 000" },
	{ "lsr.l #1,%d1", "E2 89", "1110 001 0 10 0 01 001" },
	{ "asl.w #3,%d2", "E7 42", "1110 011 1 01 0 00 010" },
	{ "asr.b %d1,%d0", "E2 20", "1110 001 0 00 1 00 000: the count is in d1" },
	{ "lsl.l %d2,%d3", "E5 AB", "1110 010 1 10 1 01 011" },
	{ "lsr.l #8,%d4", "E0 8C", "1110 000 0 10 0 01 100: a count of 8 is 0" },
	{ "lsl %d1,%d0", "E3 68", "1110 001 1 01 1 01 000: no suffix is a word" },
	{ "lsl.w (%a0)", "E3 D0", "memory: 1110 001 1 11 010 000" },
	{ "asr.w 4(%a1)", "E0 E9 00 04", "1110 000 0 11 101 001" },
	{ "asl.w (%a2)+", "E1 DA", "1110 000 1 11 011 010" },
	{ "lsr.w -(%a3)", "E2 E3", "1110 001 0 11 100 011" },
	{ "asr.l %d7,%d7", "EE A7", "1110 111 0 10 1 00 111" }
};

/*
 * The remaining instructions: extend, swap, the condition sets, jumps, link, movem, trap and the ones without operands.
 *
 * Values referenced: [M68KPRM] EXT 0100 100 opmode 000 rrr (010, 011, 111), SWAP 0100 1000 0100 0rrr, Scc
 * 0101 cccc 11 ea, JSR 0100 1110 10 ea, JMP 0100 1110 11 ea, LINK 0100 1110 0101 0rrr (word) and 0100 1000
 * 0000 1rrr (long), UNLK 0100 1110 0101 1rrr, TRAP 0100 1110 0100 vvvv, MOVEM 0100 1d00 1s ea and the
 * register mask, NOP 4E71, RTS 4E75, ILLEGAL 4AFC.
 */
static const struct m68k_vector misc_vectors[] = {
	{ "ext.w %d0", "48 80", "0100 100 010 000 000" },
	{ "ext.l %d1", "48 C1", "0100 100 011 000 001" },
	{ "ext %d2", "48 82", "a missing suffix is the word form" },
	{ "extb.l %d2", "49 C2", "0100 100 111 000 010" },
	{ "swap %d3", "48 43", "0100 1000 0100 0 011" },
	{ "seq %d0", "57 C0", "0101 0111 11 000 000: condition 7" },
	{ "sne (%a0)", "56 D0", "0101 0110 11 010 000: condition 6" },
	{ "st %d1", "50 C1", "condition 0" },
	{ "sf %d2", "51 C2", "condition 1" },
	{ "seq.b %d3", "57 C3", "the byte suffix is accepted" },
	{ "shi %d0", "52 C0", "condition 2" },
	{ "sls %d0", "53 C0", "condition 3" },
	{ "scc %d0", "54 C0", "condition 4" },
	{ "shs %d0", "54 C0", "another name of condition 4" },
	{ "scs %d0", "55 C0", "condition 5" },
	{ "slo %d0", "55 C0", "another name of condition 5" },
	{ "svc %d0", "58 C0", "condition 8" },
	{ "svs %d0", "59 C0", "condition 9" },
	{ "spl %d0", "5A C0", "condition 10" },
	{ "smi %d0", "5B C0", "condition 11" },
	{ "sge %d0", "5C C0", "condition 12" },
	{ "slt %d0", "5D C0", "condition 13" },
	{ "sgt %d0", "5E C0", "condition 14" },
	{ "sle %d0", "5F C0", "condition 15" },
	{ "seq 2(%a1)", "57 E9 00 02", "0101 0111 11 101 001" },
	{ "jsr (%a0)", "4E 90", "0100 1110 10 010 000" },
	{ "jsr 8(%a1)", "4E A9 00 08", "0100 1110 10 101 001" },
	{ "jsr 0x12345678", "4E B9 12 34 56 78", "0100 1110 10 111 001" },
	{ "jsr 0x1000:w", "4E B8 10 00", "0100 1110 10 111 000" },
	{ "jsr (%pc)", "4E BA 00 00", "0100 1110 10 111 010" },
	{ "jmp (%a0)", "4E D0", "0100 1110 11 010 000" },
	{ "jmp (4,%pc,%d0.w)", "4E FB 00 04", "0100 1110 11 111 011, brief word d0 word displacement 4" },
	{ "jmp (%a2,%d1.w)", "4E F2 10 00", "0100 1110 11 110 010" },
	{ "link.w %a6,#-8", "4E 56 FF F8", "0100 1110 0101 0 110 then -8" },
	{ "link %a5,#0", "4E 55 00 00", "a missing suffix is the word form" },
	{ "link.l %a6,#-70000", "48 0E FF FE EE 90", "0100 1000 0000 1 110, -70000 = 0xFFFEEE90" },
	{ "unlk %a6", "4E 5E", "0100 1110 0101 1 110" },
	{ "unlk %sp", "4E 5F", "0100 1110 0101 1 111" },
	{ "trap #0", "4E 40", "0100 1110 0100 0000" },
	{ "trap #15", "4E 4F", "0100 1110 0100 1111" },
	{ "nop", "4E 71", "the nop word" },
	{ "rts", "4E 75", "the rts word" },
	{ "illegal", "4A FC", "the illegal word" },
	{ "movem.l %d2-%d5,-(%sp)", "48 E7 3C 00", "0100 1000 11 100 111; mask d2-d5 = bits 2-5 = 0x003C, reversed for -(An): 0x3C00" },
	{ "movem.l (%sp)+,%d2-%d5", "4C DF 00 3C", "0100 1100 11 011 111; mask 0x003C" },
	{ "movem.l %d0-%d1/%a0,(%a1)", "48 D1 01 03", "0100 1000 11 010 001; mask d0,d1,a0 = bits 0,1,8" },
	{ "movem.w %d0/%a6,-(%sp)", "48 A7 80 02", "0100 1000 10 100 111; bits 0 and 14 reversed to 15 and 1" },
	{ "movem.l 8(%a6),%d0-%d7/%a0-%a5", "4C EE 3F FF 00 08", "0100 1100 11 101 110; mask 0x3FFF; the displacement after the mask" },
	{ "movem.l %d3,-(%sp)", "48 E7 10 00", "one register: bit 3, reversed to bit 12" },
	{ "movem.l 4(%pc),%a0-%a1", "4C FA 03 00 00 04", "0100 1100 11 111 010; mask a0,a1 = bits 8,9" },
	{ "movem.l %a0-%sp,-(%sp)", "48 E7 00 FF", "all address registers: bits 8-15 reversed to bits 7-0" },
	{ "movem.l %d0-%d7/%a0-%a7,(%a0)", "48 D0 FF FF", "every register: mask 0xFFFF" },
	{ "movem.w (%a0)+,%d1", "4C 98 00 02", "0100 1100 10 011 000; mask bit 1" },
	{ "movem.l %d0,0x1000:w", "48 F8 00 01 10 00", "0100 1000 11 111 000: the mask, then the short address" }
};

/*
 * The branches to a label of the same section: the assembler resolves the displacement.
 *
 * Values referenced: [M68KPRM] Bcc, BRA, BSR: 0110 cccc dddddddd, the 8-bit displacement 0 meaning a 16-bit
 * displacement follows and 0xFF a 32-bit one; the displacement counts from the address of the instruction plus 2.
 */
static const struct m68k_vector branch_vectors[] = {
	{ "bra.s target\nnop\ntarget:", "60 02 4E 71", "target at 4, the program counter 2: displacement 2" },
	{ "target: nop\nbra.s target", "4E 71 60 FC", "target at 0, the program counter 4: displacement -4 = 0xFC" },
	{ "bra.b target\nnop\ntarget:", "60 02 4E 71", ".b is the same as .s" },
	{ "bsr.w target\ntarget:", "61 00 00 02", "bsr.w is 4 bytes, target at 4, program counter 2: displacement 2" },
	{ "beq.l target\nnop\nnop\ntarget:", "67 FF 00 00 00 08 4E 71 4E 71", "6 + 4 = 10, less 2: displacement 8, low byte 0xFF" },
	{ "bne target\nnop\ntarget:", "66 00 00 04 4E 71", "no suffix is the word form: 4 + 2 = 6, less 2: displacement 4" },
	{ "target: nop\nbeq.w target", "4E 71 67 00 FF FC", "displacement 0 - 4 = -4" },
	{ "target: nop\nbra.l target", "4E 71 60 FF FF FF FF FC", "displacement 0 - 4 = -4 as a long" },
	{ "bra.s .+129", "60 7F", "displacement 127: the largest short displacement" },
	{ "bra.s .-126", "60 80", "displacement -128: the smallest" },
	{ "bra.s .+4", "60 02", "displacement 2" },
	{ "bra.s .+3", "60 01", "displacement 1" },
	{ "bra.s .+0", "60 FE", "displacement -2" },
	{ "bra.w .+2", "60 00 00 00", "a zero 16-bit displacement is allowed" },
	{ "bra.w .+32769", "60 00 7F FF", "displacement 32767" },
	{ "bra.w .-32766", "60 00 80 00", "displacement -32768" },
	{ "bsr.l .+2", "61 FF 00 00 00 00", "a zero long displacement" }
};

/*
 * The relocation vectors: operands that hold a symbol.
 *
 * Values referenced: [M68KPRM] 2.2.11 and 2.2.13 (the program counter of a PC-relative mode is the address of
 * the extension word) and the type numbers of lib/zc_elf.h.  The addend of a PC-relative relocation is the
 * constant of the expression plus the distance from the program counter to the field.
 */
static const struct m68k_reloc_vector reloc_vectors[] = {
	{ "move.l #sym,%d0", "20 3C 00 00 00 00", 1, { { ZC_R_68K_32, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "a long immediate: R_68K_32" },
	{ "move.l #sym+4,%d0", "20 3C 00 00 00 00", 1, { { ZC_R_68K_32, 2, 4, "sym" }, { 0, 0, 0, NULL } }, "the addend is the constant" },
	{ "move.w #sym,%d0", "30 3C 00 00", 1, { { ZC_R_68K_16, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "a word immediate: R_68K_16" },
	{ "move.l sym,%d0", "20 39 00 00 00 00", 1, { { ZC_R_68K_32, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "an absolute long address" },
	{ "move.l %d0,sym", "23 C0 00 00 00 00", 1, { { ZC_R_68K_32, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "the destination's absolute address" },
	{ "move.l #sym1,sym2", "23 FC 00 00 00 00 00 00 00 00", 2, { { ZC_R_68K_32, 2, 0, "sym1" }, { ZC_R_68K_32, 6, 0, "sym2" } }, "the immediate, then the address" },
	{ "move.l sym(%a0),%d0", "20 28 00 00", 1, { { ZC_R_68K_16, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "a 16-bit displacement: R_68K_16" },
	{ "move.l sym:w,%d0", "20 38 00 00", 1, { { ZC_R_68K_16, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "an absolute short address" },
	{ "lea sym(%pc),%a0", "41 FA 00 00", 1, { { ZC_R_68K_PC16, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "PC-relative 16: the field is the extension word, so no bias" },
	{ "lea sym+6(%pc),%a0", "41 FA 00 00", 1, { { ZC_R_68K_PC16, 2, 6, "sym" }, { 0, 0, 0, NULL } }, "the constant is the addend" },
	{ "move.l sym(%pc),%d0", "20 3A 00 00", 1, { { ZC_R_68K_PC16, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "the same for the source of a move" },
	{ "cmpi.w #7,sym(%pc)", "0C 7A 00 07 00 00", 1, { { ZC_R_68K_PC16, 4, 0, "sym" }, { 0, 0, 0, NULL } }, "the program counter is the displacement word itself, at offset 4" },
	{ "movem.l sym(%pc),%d0", "4C FA 00 01 00 00", 1, { { ZC_R_68K_PC16, 4, 0, "sym" }, { 0, 0, 0, NULL } }, "the mask word is between the operation word and the displacement" },
	{ "addi.l #sym,%d0", "06 80 00 00 00 00", 1, { { ZC_R_68K_32, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "a long immediate" },
	{ "move.l (sym,%a0,%d1.l),%d0", "20 30 19 30 00 00 00 00", 1, { { ZC_R_68K_32, 4, 0, "sym" }, { 0, 0, 0, NULL } }, "a full extension word with a long base displacement: 0x1930" },
	{ "lea (sym,%pc,%d1.l),%a0", "41 FB 19 30 00 00 00 00", 1, { { ZC_R_68K_PC32, 4, 2, "sym" }, { 0, 0, 0, NULL } }, "the field is 2 bytes after the extension word, which holds the program counter" },
	{ "bra.l sym", "60 FF 00 00 00 00", 1, { { ZC_R_68K_PC32, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "a 32-bit branch counts from the instruction plus 2, which is the field" },
	{ "bsr.l sym+8", "61 FF 00 00 00 00", 1, { { ZC_R_68K_PC32, 2, 8, "sym" }, { 0, 0, 0, NULL } }, "with an addend" },
	{ "bsr.w sym", "61 00 00 00", 1, { { ZC_R_68K_PC16, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "a 16-bit branch" },
	{ "bne sym", "66 00 00 00", 1, { { ZC_R_68K_PC16, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "no suffix is the word form" },
	{ "bra.s sym", "60 00", 1, { { ZC_R_68K_PC8, 1, -1, "sym" }, { 0, 0, 0, NULL } }, "the 8-bit field is the low byte of the operation word, one byte before the program counter" },
	{ "beq.b sym", "67 00", 1, { { ZC_R_68K_PC8, 1, -1, "sym" }, { 0, 0, 0, NULL } }, ".b is the same as .s" },
	{ "jsr sym", "4E B9 00 00 00 00", 1, { { ZC_R_68K_32, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "jsr to a symbol is an absolute long address" },
	{ "jmp sym+2", "4E F9 00 00 00 00", 1, { { ZC_R_68K_32, 2, 2, "sym" }, { 0, 0, 0, NULL } }, "jmp the same" },
	{ "nop\njsr sym", "4E 71 4E B9 00 00 00 00", 1, { { ZC_R_68K_32, 4, 0, "sym" }, { 0, 0, 0, NULL } }, "the offset counts from the section start" },
	{ "jsr __libc_init", "4E B9 00 00 00 00", 1, { { ZC_R_68K_32, 2, 0, "__libc_init" }, { 0, 0, 0, NULL } }, "a symbol name longer than a register name is a symbol" },
	{ "move.l averylongsymbolname+12,%d0", "20 39 00 00 00 00", 1, { { ZC_R_68K_32, 2, 12, "averylongsymbolname" }, { 0, 0, 0, NULL } }, "a long name with an addend" },
	{ "move.w #sym,%d0", "30 3C 00 00", 1, { { ZC_R_68K_16, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "a word immediate with a symbol" },
	{ "pea sym", "48 79 00 00 00 00", 1, { { ZC_R_68K_32, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "pea of an address" },
	{ ".long sym", "00 00 00 00", 1, { { ZC_R_68K_32, 0, 0, "sym" }, { 0, 0, 0, NULL } }, "a data long: R_68K_32" },
	{ ".short sym", "00 00", 1, { { ZC_R_68K_16, 0, 0, "sym" }, { 0, 0, 0, NULL } }, "a data short: R_68K_16" },
	{ ".byte sym", "00", 1, { { ZC_R_68K_8, 0, 0, "sym" }, { 0, 0, 0, NULL } }, "a data byte: R_68K_8" },
	{ ".long sym-.", "00 00 00 00", 1, { { ZC_R_68K_PC32, 0, 0, "sym" }, { 0, 0, 0, NULL } }, "the distance from the place: R_68K_PC32" },
	{ "nop\n.short sym-.", "4E 71 00 00", 1, { { ZC_R_68K_PC16, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "R_68K_PC16" },
	{ "nop\n.byte sym-.", "4E 71 00", 1, { { ZC_R_68K_PC8, 2, 0, "sym" }, { 0, 0, 0, NULL } }, "R_68K_PC8" }
};

/*
 * The cases of the fixup writer.
 *
 * Values referenced: lib/zc_elf.h numbers, the field sizes and the ranges (a value is accepted as signed or
 * unsigned for the absolute types, as signed for the PC-relative types).
 */
static const struct fixup_case fixup_cases[] = {
	{ ZC_R_68K_32, 4, 0, 0, 0, "00 00 00 00" },
	{ ZC_R_68K_32, 4, 0, 0x12345678, 0, "12 34 56 78" },
	{ ZC_R_68K_32, 4, 0, -1, 0, "FF FF FF FF" },
	{ ZC_R_68K_32, 4, 0, 4294967295, 0, "FF FF FF FF" },
	{ ZC_R_68K_32, 4, 0, -2147483648, 0, "80 00 00 00" },
	{ ZC_R_68K_32, 4, 0, 4294967296, -1, NULL },
	{ ZC_R_68K_32, 4, 0, -2147483649, -1, NULL },
	{ ZC_R_68K_16, 2, 0, 0x1234, 0, "12 34" },
	{ ZC_R_68K_16, 2, 0, -32768, 0, "80 00" },
	{ ZC_R_68K_16, 2, 0, 65535, 0, "FF FF" },
	{ ZC_R_68K_16, 2, 0, 65536, -1, NULL },
	{ ZC_R_68K_16, 2, 0, -32769, -1, NULL },
	{ ZC_R_68K_8, 1, 0, 255, 0, "FF" },
	{ ZC_R_68K_8, 1, 0, -128, 0, "80" },
	{ ZC_R_68K_8, 1, 0, 256, -1, NULL },
	{ ZC_R_68K_8, 1, 0, -129, -1, NULL },
	{ ZC_R_68K_PC32, 4, 0, -4, 0, "FF FF FF FC" },
	{ ZC_R_68K_PC32, 4, 0, 2147483647, 0, "7F FF FF FF" },
	{ ZC_R_68K_PC32, 4, 0, 2147483648, -1, NULL },
	{ ZC_R_68K_PC32, 4, 0, -2147483648, 0, "80 00 00 00" },
	{ ZC_R_68K_PC32, 4, 0, -2147483649, -1, NULL },
	{ ZC_R_68K_PC16, 2, 0, 32767, 0, "7F FF" },
	{ ZC_R_68K_PC16, 2, 0, -32768, 0, "80 00" },
	{ ZC_R_68K_PC16, 2, 0, 32768, -1, NULL },
	{ ZC_R_68K_PC16, 2, 0, -32769, -1, NULL },
	{ ZC_R_68K_PC8, 1, 0, 127, 0, "7F" },
	{ ZC_R_68K_PC8, 1, 0, -128, 0, "80" },
	{ ZC_R_68K_PC8, 1, 0, 128, -1, NULL },
	{ ZC_R_68K_PC8, 1, 0, -129, -1, NULL },
	{ ZC_R_68K_PC8, 1, 0, 0, -1, NULL },
	{ ZC_R_68K_PC8, 1, 0, -1, -1, NULL },
	{ ZC_R_68K_PC8, 1, 0, 1, 0, "01" },
	{ ZC_R_68K_PC8, 1, 0, -2, 0, "FE" },
	{ ZC_R_68K_PC8, 1, AS_FIXUP_DATA, 0, 0, "00" },
	{ ZC_R_68K_PC8, 1, AS_FIXUP_DATA, -1, 0, "FF" },
	{ ZC_R_68K_32, 2, 0, 0, -1, NULL },
	{ ZC_R_68K_32, 1, 0, 0, -1, NULL },
	{ ZC_R_68K_16, 4, 0, 0, -1, NULL },
	{ ZC_R_68K_8, 2, 0, 0, -1, NULL },
	{ ZC_R_68K_PC32, 2, 0, 0, -1, NULL },
	{ ZC_R_68K_PC16, 4, 0, 0, -1, NULL },
	{ ZC_R_68K_NONE, 4, 0, 0, -1, NULL },
	{ ZC_R_68K_GOT32, 4, 0, 0, -1, NULL },
	{ ZC_R_68K_PLT32, 4, 0, 0, -1, NULL },
	{ ZC_R_68K_TLS_LE32, 4, 0, 0, -1, NULL },
	{ 99, 4, 0, 0, -1, NULL }
};

/*
 * The texts every one of which the assembler must refuse, each for the reason named in the comment above its group.
 */
static const char *const rejected_texts[] = {
	/* An unknown mnemonic, a missing operand, or too many. */
	"foo %d0", "move.l %d0", "move.l", "move.l %d0,%d1,%d2", "nop %d0", "rts %a0", "move.l %d0,", "trap", "unlk", "swap",
	"fmove.d %fp0,%fp1", "add.l", "bra", "movem.l %d0",

	/* An address register as a byte, and byte operations that have no byte form. */
	"move.b %a0,%d0", "add.b %a0,%d0", "cmp.b %a0,%d0", "tst.b %a0", "addq.b #1,%a0", "subq.b #1,%a1", "adda.b %d0,%a0", "move.b %d0,%a1",
	"movea.b %d0,%a1", "cmpa.b %d0,%a1",

	/* A destination that cannot be written: an immediate value, a PC-relative address, or an address register. */
	"move.l %d0,#4", "move.l %d0,8(%pc)", "move.l %d0,(4,%pc,%d1.w)", "clr.l %a0", "clr.l #1", "clr.l 4(%pc)", "neg.l %a0", "not.l #1",
	"addi.l #1,%a0", "addi.l #1,#2", "addi.l #1,4(%pc)", "andi.l #1,%a0", "subi.l #1,%a0", "ori.l #1,#2", "eori.l #1,4(%pc)",
	"cmpi.l #1,%a0", "cmpi.l #1,#2", "scc %a0", "seq #1", "seq 4(%pc)", "addq.l #1,4(%pc)", "addq.l #1,#2", "or.l %d0,#1", "and.l %d0,%a1",
	"add.l %d0,4(%pc)", "sub.l %d0,#1", "eor.l %d0,#1", "eor.l %d0,%a1", "eor.l %d0,4(%pc)", "lsl.w %d0,%a1", "move.l %d0,%a1+",

	/* Operands in the wrong place. */
	"moveq #1,%a0", "moveq %d0,%d1", "moveq (%a0),%d1", "lea %d0,%a0", "lea (%a0),%d0", "lea (%a0)+,%a1", "lea -(%a0),%a1", "lea #4,%a0",
	"pea %d0", "pea %a0", "pea (%a0)+", "pea #1", "jsr %d0", "jsr %a0", "jsr (%a0)+", "jsr -(%a0)", "jsr #4", "jmp %d1",
	"adda.l %d0,%d1", "adda.l %d0,(%a0)", "suba.l %d0,%d1", "cmpa.l %d0,%d1", "eor.l (%a0),%d0", "eor.l #1,%d0", "cmp.l %d0,#1",
	"cmp.l %d0,(%a1)", "cmp.l %d0,4(%a1)", "and.l %a0,%d0", "or.l %a0,%d0", "and.l #1,%a0", "or.l (%a0),(%a1)", "add.l (%a0),(%a1)",
	"add.l 4(%pc),(%a0)", "addi.l %d0,%d1", "addi.l (%a0),%d1", "addx.l %d0,(%a0)", "addx.l (%a0)+,(%a1)+", "addx.l -(%a0),%d1",
	"addx.l #1,%d0", "subx.l %d0,%a0", "link %d0,#1", "link %a0,%d1", "link %a0,(%a1)", "unlk %d0", "unlk (%a0)", "unlk #1",
	"ext.l %a0", "ext.l (%a0)", "extb.l #1", "swap %a0", "swap (%a0)", "seq.l %d0", "seq.w %d0", "sne %d0,%d1", "trap %d0", "trap (%a0)",
	"bra %d0", "bra (%a0)", "bra #1", "bra 4(%a0)", "bra -(%a0)", "bra %a0", "bsr %d0", "beq (%a0)", "bne 4(%pc)",

	/* Constants out of range. */
	"addq.l #sym+2,%d0", "subq.l #sym+1,%d0", "moveq #sym+2,%d0", "trap #sym+2", "lsl.l #sym+2,%d0", "asr.w #sym+1,%d1", "link.w %a6,#0,%d0",
	"move.l %d0,%d1 junk", "move.l %d0,%d1 %d2", "rts junk junk", "nop 1 2 3",
	"moveq #128,%d0", "moveq #-129,%d0", "moveq #256,%d0", "addq.l #0,%d0", "addq.l #9,%d0", "addq.l #-1,%d0", "subq.l #0,%d0", "subq.l #9,%d0",
	"addq.l %d0,%d1", "addq.l #sym,%d0", "moveq #sym,%d0", "trap #16", "trap #-1", "trap #sym", "lsl.l #9,%d0", "lsl.l #0,%d0", "lsl.l #-1,%d0",
	"asr.l #sym,%d0", "move.b #256,%d0", "move.b #-129,%d0", "move.w #65536,%d0", "move.w #-32769,%d0", "move.l #4294967296,%d0",
	"move.l #-2147483649,%d0", "addi.b #256,%d0", "addi.w #65536,%d0", "cmpi.b #-129,%d0", "move.b #sym,%d0", "addi.b #sym,%d0",
	"link.w %a6,#32768", "link.w %a6,#-32769", "link.l %a6,#4294967296", "move.l 32768(%a0),%d0", "move.l -32769(%a0),%d0",
	"move.l 32768(%pc),%d0", "move.l -32769(%pc),%d0", "move.l 40000:w,%d0", "move.l -32769:w,%d0", "move.l 4294967296,%d0",
	"move.l (4294967296,%a0,%d1.l),%d0", "move.l (-2147483649,%a0,%d1.l),%d0",

	/* Shifts with an unsuitable operand or size. */
	"lsl.l %a0,%d0", "lsl.l (%a0),%d0", "lsl.b (%a0)", "lsl.l (%a0)", "lsl.w %d0", "lsl.l #1,(%a0)", "lsl.l #1,%a0", "asr.w #1", "asl.l #1,%d0,%d1",
	"lsl.w #1,4(%pc)", "lsl.w 4(%pc)", "lsl.w #1", "asl.w %a0",

	/* Sizes the instruction does not take. */
	"move.x %d0,%d1", "move.s %d0,%d1", "move.d %d0,%d1", "moveq.w #1,%d0", "moveq.b #1,%d0", "lea.w (%a0),%a1", "lea.b (%a0),%a1", "pea.w (%a0)",
	"swap.l %d0", "swap.b %d0", "ext.b %d0", "extb.w %d0", "extb.b %d0", "rts.w", "nop.l", "illegal.w", "jsr.l (%a0)", "jmp.w (%a0)", "unlk.l %a0",
	"trap.w #1", "link.b %a0,#1", "muls.b %d0,%d1", "mulu.b %d0,%d1", "divs.b %d0,%d1", "divsl.w %d0,%d1:%d2", "divul.w %d0,%d1:%d2",
	"movem.b %d0,(%a0)", "add.x %d0,%d1", "bra.x sym", "bne.d sym", "movea.x %d0,%a1", "clr.s %d0",

	/* Multiply and divide with bad registers. */
	"muls.l %d0,%a0", "muls.l %d0,(%a0)", "muls.l %d1,%d1:%d1", "mulu.l %d1,%d2:%d2", "divsl.l %d0,%d1", "divul.l %d0,%d1", "divs.l %d0,%d1:%d1",
	"divu.l %d0,%d1:%d1", "muls.w %a0,%d0", "muls.w %d0,%a1", "muls.w %d0,%d1:%d2", "muls.w %d0,(%a1)", "divs.w %d0,%a1", "divu.w (%a0),(%a1)",
	"muls.l %a0,%d0", "divs.l %a0,%d0",

	/* Movem with operands that are no list and memory, or a mode the instruction does not allow. */
	"movem.l %d0,%d1", "movem.l (%a0),(%a1)", "movem.l %d0-%d1,(%a0)+", "movem.l -(%a0),%d0", "movem.l %d0,4(%pc)", "movem.l %d0,(4,%pc,%d1.w)",
	"movem.l %fp0,(%a0)", "movem.l (%a0),%fp0", "movem.l %d0,#1", "movem.l #1,%d0", "movem.l %d0-%d3,%d4-%d5", "movem.l %d0-%d3", "movem.w %fp0-%fp3,(%a0)",
	"movem.l %d0,%a1", "movem.l %d0/%a1,%d2",

	/* Index operands that are not allowed. */
	"move.l (%a0,%d1),%d0", "move.l (%a0,%d1*2),%d0", "move.l (%a0,%d1.l*3),%d0", "move.l (%a0,%d1.l*16),%d0", "move.l (%a0,%d1.b),%d0", "move.l (%a0,%d1.x),%d0", "move.l (%a0,%a1.l,%d2.l),%d0",
	"move.l (%a0,%fp0.l),%d0", "move.l (%a0,#1),%d0", "move.l (%a0,sym),%d0", "move.l (%d0),%d1", "move.l 4(%d0),%d1", "move.l (4,%d0),%d1",
	"move.l (%a0,%pc),%d0", "move.l (%pc,%pc),%d0", "move.l (%a0,%d1.l*),%d0", "move.l (%a0,%d1.l*x),%d0", "move.l (%a0",
	"move.l 4(%a0",

	/* Registers and operand shapes that do not exist. */
	"move.l %d8,%d0", "move.l %a8,%d0", "move.l %pc,%d0", "move.l %fp0,%d0", "move.l %fpcr,%d0", "move.l %d0:%d1,%d2", "move.l %d0-%d1,%d2",
	"move.l %d1x,%d0", "move.l %d10,%d0", "move.l %a12,%d0", "move.l %dd,%d0", "move.l %fp,%d0x", "move.l %fpx,%d0", "move.l %fp00,%d0", "move.l %fp1x,%d0", "move.l %spp,%d0",
	"move.l -2147483649,%d0", "bxx sym", "sxx %d0", "bz %d0", "bfoo sym", "bhs2 sym",
	"abcdefghijklmnopqrstuvwxyzabcd %d0", "abcdefghijklmnopqrstuvw %d0", "abcdefghijklmnopqrstuvwx %d0",
	"move.l %foo,%d0", "move.l %,%d0", "move.l #,%d0", "move.l 4(,%d0", "move.l (),%d0", "move.l %d0:,%d1", "move.l %d0:%a1,%d1", "move.l 100:x,%d0",
	"move.l 100:,%d0", "move.l -(%d0),%d1", "move.l -(%pc),%d1", "move.l %d0-%a1,%d2", "movem.l %d1-%d0,(%a0)", "movem.l %d0/,(%a0)", "movem.l %fp0-%d1,(%a0)",
	"move.l (%a0)+ x,%d0", "move.l %d0 %d1",

	/* A short branch whose displacement is a marker value, or out of range. */
	"bra.s next\nnext:", "bra.s .+1", "beq.s .+2", "bsr.b .+1", "bra.s .+130", "bra.s .-127", "bra.w .+40000", "bra.w .-32767"
};

static int capture_instruction(struct as_ctx *ctx, const char *mnemonic, struct as_lexer *lex);
static int parse_operands(const char *text);
static void open_diagnostic_stream(void);
static void make_test_ops(void);
static int assemble_text(const char *text, struct zc_obj *obj, struct zc_diag *diag);
static size_t parse_hex(const char *hex, unsigned char *out, size_t capacity);
static const struct zc_obj_section *text_section(const struct zc_obj *obj);
static void format_bytes(const unsigned char *bytes, size_t length, char *out, size_t capacity);
static void check_bytes(const char *text, const unsigned char *actual, size_t actual_length, const unsigned char *expected, size_t expected_length);
static void check_relocations(const char *text, const struct zc_obj *obj, unsigned expected_count, const struct m68k_expected_reloc *expected);
static void check_expected_text(const char *text, const unsigned char *expected, size_t expected_length);
static void check_words(const char *text, const unsigned *words, unsigned count);
static void check_vector(const struct m68k_vector *vector);
static void check_reloc_vector(const struct m68k_reloc_vector *vector);
static void check_rejected(const char *text);
static void run_vectors(const struct m68k_vector *vectors, unsigned count);
static int name_is_first_word(const char *text, const char *name);
static int name_has_vector(const char *name);
static void check_mnemonic_has_vector(const char *name);
static struct m68k_asm_operand op_none(void);
static struct m68k_asm_operand op_dreg(unsigned number);
static struct m68k_asm_operand op_areg(unsigned number);
static struct m68k_asm_operand op_imm(int64_t value);
static struct m68k_asm_operand op_kind(enum m68k_operand_kind kind, unsigned number, int64_t value);
static struct m68k_asm_operand op_index(enum m68k_operand_kind kind, unsigned number, int64_t value, unsigned index_reg, unsigned index_size, unsigned scale);
static struct m68k_asm_operand op_symbol(enum m68k_operand_kind kind, unsigned number, uint32_t symbol, int64_t value);
static struct m68k_asm_operand op_list(uint32_t mask);
static struct m68k_asm_operand op_pair(unsigned first, unsigned second);
static void make_inst(struct m68k_asm_inst *inst, const char *mnemonic, enum m68k_size size, unsigned count, struct m68k_asm_operand first, struct m68k_asm_operand second);
static void check_format(const char *mnemonic, enum m68k_size size, unsigned count, struct m68k_asm_operand first, struct m68k_asm_operand second, const char *expected, int reassemble);
static void check_error(const struct m68k_asm_inst *inst, const char *expected_message);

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
	/* The target is the m68k target's description under another name. */
	memcpy(&test_target, &zc_target_m68k, sizeof(test_target));
	test_target.name = "m68k-test";

	/* The operation table is the six hooks of the encoder. */
	test_ops.target = &test_target;
	test_ops.comment_chars = "|";
	test_ops.instruction = m68k_as_instruction;
	test_ops.apply_fixup = m68k_as_apply_fixup;
	test_ops.modifier = m68k_as_modifier;
	test_ops.directive = m68k_as_directive;
	test_ops.data_reloc = m68k_as_data_reloc;
	test_ops.fill_code = m68k_as_fill_code;

	/* The parser tests use the same table with an instruction hook that only parses. */
	capture_ops = test_ops;
	capture_ops.instruction = capture_instruction;
}

/*
 * The instruction hook of the parser tests: parses up to two operands and keeps them.
 */
static int
capture_instruction(
	struct as_ctx *ctx,
	const char *mnemonic,
	struct as_lexer *lex)
{
	int at_end;
	int accepted;
	int status;

	/* The mnemonic is only a marker. */
	ZC_UNUSED_PARAMETER(mnemonic);

	/* Parses the operands separated by commas. */
	memset(captured, 0, sizeof(captured));
	captured_count = 0;
	capture_status = 0;
	at_end = as_lex_at_end(lex);
	while (!at_end && captured_count < 2) {
		status = m68k_parse_operand(ctx, lex, &captured[captured_count]);
		if (status != 0) {
			capture_status = -1;
			return -1;
		}
		captured_count++;
		accepted = as_lex_accept(lex, ',');
		if (!accepted)
			break;
	}

	/* Succeeded: the operands are kept. */
	return 0;
}

/*
 * Parses the operands of a text with the parser tests' hook: the assembler's status.
 */
static int
parse_operands(
	const char *text)
{
	struct zc_obj obj;
	struct zc_diag diag;
	char statement[TEXT_SIZE];
	int status;

	/* Writes the statement with a marker mnemonic and assembles it. */
	sprintf(statement, "p %s", text);
	open_diagnostic_stream();
	zc_diag_init(&diag, "test_m68k_enc", diagnostic_stream);
	zc_obj_init(&obj, &test_target);
	status = as_assemble_ops("test.s", statement, strlen(statement), &test_target, &capture_ops, &obj, &diag);
	zc_obj_free(&obj);

	/* The status of the assembly. */
	return status;
}

/*
 * Assembles a text with the m68k operation table: 0, or -1 when the assembler reported an error.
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
	zc_diag_init(diag, "test_m68k_enc", diagnostic_stream);
	zc_obj_init(obj, &test_target);

	/* Assembles the text. */
	status = as_assemble_ops("test.s", text, strlen(text), &test_target, &test_ops, obj, diag);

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
	const struct m68k_expected_reloc *expected)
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
 * Assembles a text and checks that it is the 16-bit words given, written big endian.
 */
static void
check_words(
	const char *text,
	const unsigned *words,
	unsigned count)
{
	unsigned char expected[BYTES_SIZE];
	unsigned index;

	/* Each word is two bytes, the high byte first. */
	for (index = 0;
	     index < count;
	     index++) {
		expected[index * 2] = (unsigned char)(words[index] >> 8);
		expected[index * 2 + 1] = (unsigned char)(words[index] & 0xFF);
	}
	check_expected_text(text, expected, count * 2U);
}

/*
 * Checks one vector: the text assembles to the bytes and leaves no relocation.
 */
static void
check_vector(
	const struct m68k_vector *vector)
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
	const struct m68k_reloc_vector *vector)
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
	const struct m68k_vector *vectors,
	unsigned count)
{
	unsigned index;

	/* One check per vector; a row with no bytes is not a vector. */
	for (index = 0;
	     index < count;
	     index++) {
		if (vectors[index].bytes[0] == '\0')
			continue;
		check_vector(&vectors[index]);
	}
}

/*
 * Tells whether a text begins with a name followed by a dot, a space or the end of the text.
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
	if (text[length] == ' ' || text[length] == '\0' || text[length] == '.')
		return 1;

	/* A longer word that begins with the name is another word. */
	return 0;
}

/*
 * Tells whether any worked vector has this mnemonic as the first word.
 */
static int
name_has_vector(
	const char *name)
{
	static const struct m68k_vector *const tables[] = {
		move_vectors, address_vectors, unary_vectors, arith_vectors, immediate_vectors, muldiv_vectors,
		shift_vectors, misc_vectors, branch_vectors
	};
	static const unsigned counts[] = {
		ZC_COUNTOF(move_vectors), ZC_COUNTOF(address_vectors), ZC_COUNTOF(unary_vectors), ZC_COUNTOF(arith_vectors),
		ZC_COUNTOF(immediate_vectors), ZC_COUNTOF(muldiv_vectors), ZC_COUNTOF(shift_vectors), ZC_COUNTOF(misc_vectors), ZC_COUNTOF(branch_vectors)
	};
	const char *text;
	unsigned table;
	unsigned row;
	int found;

	/* Looks through every table of vectors that has bytes. */
	for (table = 0;
	     table < ZC_COUNTOF(tables);
	     table++) {
		for (row = 0;
		     row < counts[table];
		     row++) {
			text = tables[table][row].text;
			if (tables[table][row].bytes[0] == '\0')
				continue;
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
 * Builds an operand of no kind.
 */
static struct m68k_asm_operand
op_none(void)
{
	struct m68k_asm_operand operand;

	/* All zero is the empty operand. */
	memset(&operand, 0, sizeof(operand));

	/* The operand. */
	return operand;
}

/*
 * Builds a data register operand.
 */
static struct m68k_asm_operand
op_dreg(
	unsigned number)
{
	struct m68k_asm_operand operand;

	/* A register of the data file. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = M68K_OPD_DREG;
	operand.number = number;

	/* The operand. */
	return operand;
}

/*
 * Builds an address register operand.
 */
static struct m68k_asm_operand
op_areg(
	unsigned number)
{
	struct m68k_asm_operand operand;

	/* A register of the address file. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = M68K_OPD_AREG;
	operand.number = number;

	/* The operand. */
	return operand;
}

/*
 * Builds an immediate operand with a number.
 */
static struct m68k_asm_operand
op_imm(
	int64_t value)
{
	struct m68k_asm_operand operand;

	/* A constant expression. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = M68K_OPD_IMM;
	operand.expr.is_constant = 1;
	operand.expr.value = value;

	/* The operand. */
	return operand;
}

/*
 * Builds an operand of a kind with a base register number and a constant expression.
 */
static struct m68k_asm_operand
op_kind(
	enum m68k_operand_kind kind,
	unsigned number,
	int64_t value)
{
	struct m68k_asm_operand operand;

	/* A constant expression. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = kind;
	operand.number = number;
	operand.expr.is_constant = 1;
	operand.expr.value = value;

	/* The operand. */
	return operand;
}

/*
 * Builds an indexed operand: base number, displacement, index register (0 to 15), index size (2 or 4) and scale.
 */
static struct m68k_asm_operand
op_index(
	enum m68k_operand_kind kind,
	unsigned number,
	int64_t value,
	unsigned index_reg,
	unsigned index_size,
	unsigned scale)
{
	struct m68k_asm_operand operand;

	/* The base, the displacement and the index. */
	operand = op_kind(kind, number, value);
	operand.index_reg = index_reg;
	operand.index_size = index_size;
	operand.scale = scale;

	/* The operand. */
	return operand;
}

/*
 * Builds an operand whose expression holds a symbol of the given id and a constant.
 */
static struct m68k_asm_operand
op_symbol(
	enum m68k_operand_kind kind,
	unsigned number,
	uint32_t symbol,
	int64_t value)
{
	struct m68k_asm_operand operand;

	/* A symbol plus a constant. */
	operand = op_kind(kind, number, value);
	operand.expr.is_constant = 0;
	operand.expr.symbol = symbol;

	/* The operand. */
	return operand;
}

/*
 * Builds a register list operand from a mask (bit 0 is d0, bit 8 is a0, bit 16 is fp0).
 */
static struct m68k_asm_operand
op_list(
	uint32_t mask)
{
	struct m68k_asm_operand operand;

	/* A list. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = M68K_OPD_REGLIST;
	operand.reglist = mask;

	/* The operand. */
	return operand;
}

/*
 * Builds a register pair operand: the first register written and the second.
 */
static struct m68k_asm_operand
op_pair(
	unsigned first,
	unsigned second)
{
	struct m68k_asm_operand operand;

	/* A pair of data registers. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = M68K_OPD_DPAIR;
	operand.number = first;
	operand.index_reg = second;

	/* The operand. */
	return operand;
}

/*
 * Fills an instruction from its parts.
 */
static void
make_inst(
	struct m68k_asm_inst *inst,
	const char *mnemonic,
	enum m68k_size size,
	unsigned count,
	struct m68k_asm_operand first,
	struct m68k_asm_operand second)
{
	/* The mnemonic, the size and the operands. */
	memset(inst, 0, sizeof(*inst));
	inst->mnemonic = mnemonic;
	inst->size = size;
	inst->operand_count = count;
	inst->op[0] = first;
	inst->op[1] = second;
}

/*
 * Checks the canonical text of one instruction, and (when asked) that the text assembles to the bytes the
 * encoder gives the instruction itself.
 */
static void
check_format(
	const char *mnemonic,
	enum m68k_size size,
	unsigned count,
	struct m68k_asm_operand first,
	struct m68k_asm_operand second,
	const char *expected,
	int reassemble)
{
	struct m68k_asm_inst inst;
	struct m68k_encoded encoded;
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	unsigned char bytes[BYTES_SIZE];
	const char *message;
	char text[TEXT_SIZE];
	unsigned index;
	int status;

	/* Builds the instruction from its parts. */
	make_inst(&inst, mnemonic, size, count, first, second);

	/* Writes the text and compares it with the text the rules give. */
	status = m68k_format_inst(&inst, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, expected);

	/* Every buffer too small for the text is refused, whichever piece of the text does not fit. */
	for (index = 0;
	     index <= strlen(expected);
	     index++) {
		status = m68k_format_inst(&inst, text, index);
		CHECK_I64(status, -1);
	}
	status = m68k_format_inst(&inst, text, strlen(expected) + 1);
	CHECK_I64(status, 0);
	CHECK_STR(text, expected);
	if (!reassemble)
		return;

	/* The text must assemble to the bytes of the instruction. */
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	status = assemble_text(text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		sprintf(check_message, "[%.200s] the canonical text did not assemble", text);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}
	for (index = 0;
	     index < encoded.word_count;
	     index++) {
		bytes[index * 2] = (unsigned char)(encoded.words[index] >> 8);
		bytes[index * 2 + 1] = (unsigned char)(encoded.words[index] & 0xFF);
	}
	section = text_section(&obj);
	check_bytes(text, section->data.data, section->data.length, bytes, encoded.word_count * 2U);
	zc_obj_free(&obj);
}

/*
 * Checks that the encoder alone refuses an instruction with the message.
 */
static void
check_error(
	const struct m68k_asm_inst *inst,
	const char *expected_message)
{
	struct m68k_encoded encoded;
	const char *message;
	int status;

	/* The refusal and its reason. */
	status = m68k_encode(inst, &encoded, &message);
	CHECK_I64(status, -1);
	CHECK_STR(message, expected_message);
	CHECK_U64(encoded.word_count, 0);
	CHECK_U64(encoded.fixup_count, 0);
}

/* Checks the worked vectors of every instruction group. */
static void
test_enc_vectors(void)
{
	/* The worked vectors, group by group. */
	run_vectors(move_vectors, ZC_COUNTOF(move_vectors));
	run_vectors(address_vectors, ZC_COUNTOF(address_vectors));
	run_vectors(unary_vectors, ZC_COUNTOF(unary_vectors));
	run_vectors(arith_vectors, ZC_COUNTOF(arith_vectors));
	run_vectors(immediate_vectors, ZC_COUNTOF(immediate_vectors));
	run_vectors(muldiv_vectors, ZC_COUNTOF(muldiv_vectors));
	run_vectors(shift_vectors, ZC_COUNTOF(shift_vectors));
	run_vectors(misc_vectors, ZC_COUNTOF(misc_vectors));
	run_vectors(branch_vectors, ZC_COUNTOF(branch_vectors));
}

/* Checks the sweeps: every register, every count and every condition, with words from the formulas of the manual. */
static void
test_enc_sweeps(void)
{
	static const struct {
		const char *name;
		unsigned base;
	} move_sizes[3] = {
		{ "move.l", 0x2000 }, { "move.w", 0x3000 }, { "move.b", 0x1000 }
	};
	static const struct {
		const char *name;
		unsigned base;
	} arith[5] = {
		{ "add", 0xD000 }, { "sub", 0x9000 }, { "and", 0xC000 }, { "or", 0x8000 }, { "cmp", 0xB000 }
	};
	static const struct {
		const char *suffix;
		unsigned opmode;
	} sizes[3] = {
		{ "l", 2 }, { "w", 1 }, { "b", 0 }
	};
	static const char *const set_names[16] = {
		"st", "sf", "shi", "sls", "scc", "scs", "sne", "seq", "svc", "svs", "spl", "smi", "sge", "slt", "sgt", "sle"
	};
	static const char *const branch_names[14] = {
		"bhi", "bls", "bcc", "bcs", "bne", "beq", "bvc", "bvs", "bpl", "bmi", "bge", "blt", "bgt", "ble"
	};
	char text[TEXT_SIZE];
	unsigned words[4];
	unsigned source;
	unsigned destination;
	unsigned kind;
	unsigned size_index;
	unsigned count;
	unsigned condition;
	unsigned number;
	int value;

	/* move between every pair of data registers, in the three sizes: the size bits, the destination, the source. */
	for (kind = 0;
	     kind < 3;
	     kind++) {
		for (source = 0;
		     source < 8;
		     source++) {
			for (destination = 0;
			     destination < 8;
			     destination++) {
				sprintf(text, "%s %%d%u,%%d%u", move_sizes[kind].name, source, destination);
				words[0] = move_sizes[kind].base | (destination << 9) | source;
				check_words(text, words, 1);
			}
		}
	}

	/* add, sub, and, or and cmp between every pair of data registers: base, destination in bits 11-9, opmode, source. */
	for (kind = 0;
	     kind < 5;
	     kind++) {
		for (size_index = 0;
		     size_index < 3;
		     size_index++) {
			for (source = 0;
			     source < 8;
			     source++) {
				for (destination = 0;
				     destination < 8;
				     destination++) {
					sprintf(text, "%s.%s %%d%u,%%d%u", arith[kind].name, sizes[size_index].suffix, source, destination);
					words[0] = arith[kind].base | (destination << 9) | (sizes[size_index].opmode << 6) | source;
					check_words(text, words, 1);
				}
			}
		}
	}

	/* eor between every pair of data registers: the source in bits 11-9 and the opmode 100 to 110. */
	for (size_index = 0;
	     size_index < 3;
	     size_index++) {
		for (source = 0;
		     source < 8;
		     source++) {
			for (destination = 0;
			     destination < 8;
			     destination++) {
				sprintf(text, "eor.%s %%d%u,%%d%u", sizes[size_index].suffix, source, destination);
				words[0] = 0xB000 | (source << 9) | ((4 | sizes[size_index].opmode) << 6) | destination;
				check_words(text, words, 1);
			}
		}
	}

	/* moveq over the whole range of its byte and every register. */
	for (value = -128;
	     value < 128;
	     value++) {
		for (destination = 0;
		     destination < 8;
		     destination += 3) {
			sprintf(text, "moveq #%d,%%d%u", value, destination);
			words[0] = 0x7000 | (destination << 9) | ((unsigned)value & 0xFF);
			check_words(text, words, 1);
		}
	}

	/* addq and subq with every data 1 to 8 and every register: 8 is written as 0. */
	for (count = 1;
	     count <= 8;
	     count++) {
		for (destination = 0;
		     destination < 8;
		     destination++) {
			sprintf(text, "addq.l #%u,%%d%u", count, destination);
			words[0] = 0x5000 | ((count & 7) << 9) | (2 << 6) | destination;
			check_words(text, words, 1);
			sprintf(text, "subq.w #%u,%%a%u", count, destination);
			words[0] = 0x5100 | ((count & 7) << 9) | (1 << 6) | 8 | destination;
			check_words(text, words, 1);
		}
	}

	/* The shifts by an immediate count 1 to 8 and by a register: the logical and arithmetic, left and right. */
	for (count = 1;
	     count <= 8;
	     count++) {
		for (size_index = 0;
		     size_index < 3;
		     size_index++) {
			sprintf(text, "lsl.%s #%u,%%d5", sizes[size_index].suffix, count);
			words[0] = 0xE000 | ((count & 7) << 9) | 0x100 | (sizes[size_index].opmode << 6) | 0x08 | 5;
			check_words(text, words, 1);
			sprintf(text, "lsr.%s #%u,%%d5", sizes[size_index].suffix, count);
			words[0] = 0xE000 | ((count & 7) << 9) | (sizes[size_index].opmode << 6) | 0x08 | 5;
			check_words(text, words, 1);
			sprintf(text, "asl.%s #%u,%%d5", sizes[size_index].suffix, count);
			words[0] = 0xE000 | ((count & 7) << 9) | 0x100 | (sizes[size_index].opmode << 6) | 5;
			check_words(text, words, 1);
			sprintf(text, "asr.%s #%u,%%d5", sizes[size_index].suffix, count);
			words[0] = 0xE000 | ((count & 7) << 9) | (sizes[size_index].opmode << 6) | 5;
			check_words(text, words, 1);
		}
	}
	for (number = 0;
	     number < 8;
	     number++) {
		sprintf(text, "lsl.l %%d%u,%%d3", number);
		words[0] = 0xE000 | (number << 9) | 0x100 | (2 << 6) | 0x20 | 0x08 | 3;
		check_words(text, words, 1);
		sprintf(text, "asr.w %%d%u,%%d6", number);
		words[0] = 0xE000 | (number << 9) | (1 << 6) | 0x20 | 6;
		check_words(text, words, 1);
	}

	/* The sixteen condition sets and fourteen conditional branches (a label after the branch makes the displacement 2). */
	for (condition = 0;
	     condition < 16;
	     condition++) {
		sprintf(text, "%s %%d%u", set_names[condition], condition & 7);
		words[0] = 0x50C0 | (condition << 8) | (condition & 7);
		check_words(text, words, 1);
	}
	for (condition = 0;
	     condition < 14;
	     condition++) {
		sprintf(text, "%s.w target\ntarget:", branch_names[condition]);
		words[0] = 0x6000 | ((condition + 2) << 8);
		words[1] = 2;
		check_words(text, words, 2);
		sprintf(text, "%s.l target\ntarget:", branch_names[condition]);
		words[0] = 0x60FF | ((condition + 2) << 8);
		words[1] = 0;
		words[2] = 4;
		check_words(text, words, 3);
		sprintf(text, "%s.s target\nnop\ntarget:", branch_names[condition]);
		words[0] = 0x6000 | ((condition + 2) << 8) | 2;
		words[1] = 0x4E71;
		check_words(text, words, 2);
	}

	/* The registers of ext, extb, swap, unlk, link, lea, pea, trap. */
	for (number = 0;
	     number < 8;
	     number++) {
		sprintf(text, "ext.w %%d%u", number);
		words[0] = 0x4880 | number;
		check_words(text, words, 1);
		sprintf(text, "ext.l %%d%u", number);
		words[0] = 0x48C0 | number;
		check_words(text, words, 1);
		sprintf(text, "extb.l %%d%u", number);
		words[0] = 0x49C0 | number;
		check_words(text, words, 1);
		sprintf(text, "swap %%d%u", number);
		words[0] = 0x4840 | number;
		check_words(text, words, 1);
		sprintf(text, "unlk %%a%u", number);
		words[0] = 0x4E58 | number;
		check_words(text, words, 1);
		sprintf(text, "link.w %%a%u,#-16", number);
		words[0] = 0x4E50 | number;
		words[1] = 0xFFF0;
		check_words(text, words, 2);
		sprintf(text, "link.l %%a%u,#-16", number);
		words[0] = 0x4808 | number;
		words[1] = 0xFFFF;
		words[2] = 0xFFF0;
		check_words(text, words, 3);
		sprintf(text, "lea (%%a%u),%%a%u", number, 7 - number);
		words[0] = 0x41D0 | ((7 - number) << 9) | number;
		check_words(text, words, 1);
		sprintf(text, "pea (%%a%u)", number);
		words[0] = 0x4850 | number;
		check_words(text, words, 1);
		sprintf(text, "movea.l %%a%u,%%a%u", number, 7 - number);
		words[0] = 0x2040 | ((7 - number) << 9) | 8 | number;
		check_words(text, words, 1);
		sprintf(text, "adda.l %%d%u,%%a%u", number, 7 - number);
		words[0] = 0xD1C0 | ((7 - number) << 9) | number;
		check_words(text, words, 1);
	}
	for (number = 0;
	     number < 16;
	     number++) {
		sprintf(text, "trap #%u", number);
		words[0] = 0x4E40 | number;
		check_words(text, words, 1);
	}

	/* clr.l over every effective address mode with register 5: mode and register in bits 5-0. */
	sprintf(text, "clr.l %%d5");
	words[0] = 0x4280 | (0 << 3) | 5;
	check_words(text, words, 1);
	sprintf(text, "clr.l (%%a5)");
	words[0] = 0x4280 | (2 << 3) | 5;
	check_words(text, words, 1);
	sprintf(text, "clr.l (%%a5)+");
	words[0] = 0x4280 | (3 << 3) | 5;
	check_words(text, words, 1);
	sprintf(text, "clr.l -(%%a5)");
	words[0] = 0x4280 | (4 << 3) | 5;
	check_words(text, words, 1);
	sprintf(text, "clr.l 0x7fff(%%a5)");
	words[0] = 0x4280 | (5 << 3) | 5;
	words[1] = 0x7FFF;
	check_words(text, words, 2);
	sprintf(text, "clr.l -0x8000(%%a5)");
	words[0] = 0x4280 | (5 << 3) | 5;
	words[1] = 0x8000;
	check_words(text, words, 2);
	sprintf(text, "clr.l (2,%%a5,%%d3.w*8)");
	words[0] = 0x4280 | (6 << 3) | 5;
	words[1] = 0x3602;
	check_words(text, words, 2);
	sprintf(text, "clr.l (-1,%%a5,%%a6.l*2)");
	words[0] = 0x4280 | (6 << 3) | 5;
	words[1] = 0xEA00 | 0x0FF;
	check_words(text, words, 2);
}

/* Checks the forms of the operands as the parser reads them: with or without the percent sign, in either case, lists and pairs. */
static void
test_enc_parse(void)
{
	static const struct m68k_vector parse_vectors[] = {
		{ "move.l d1,d2", "24 01", "the percent sign of a register may be left out" },
		{ "MOVE.L %D1,%D2", "24 01", "the case of a mnemonic and a register is not significant" },
		{ "Move.L %d1,%d2", "24 01", "a mixed case mnemonic" },
		{ "move.l a7,d0", "20 0F", "0010 000 000 001 111" },
		{ "move.l sp,d0", "20 0F", "sp is a7" },
		{ "move.l %fp,%d0", "20 0E", "fp is the address register a6" },
		{ "move.l fp,d0", "20 0E", "fp without the percent sign" },
		{ "move.l  %d1 ,  %d2  ", "24 01", "spaces between the tokens" },
		{ "move.l ( %a0 ) , %d0", "20 10", "spaces inside the parentheses" },
		{ "move.l ( %a0 )+ , %d1", "22 18", "the postincrement mode" },
		{ "move.l ( 8 , %a0 ) , %d0", "20 28 00 08", "the displacement inside the parentheses" },
		{ "move.l (8,fp),d0", "20 2E 00 08", "bare names inside the parentheses" },
		{ "move.l 8(a6,d1.l),d0", "20 36 18 08", "the displacement before the parentheses with an index: 0 001 1 00 0 00001000" },
		{ "move.l (a0,a1.w*4),d0", "20 30 94 00", "an address register index: 1 001 0 10 0 00000000" },
		{ "move.l (a0,a1.w),d0", "20 30 90 00", "an address register index, no scale: 1 001 0 00 0 00000000" },
		{ "move.l (a0,d1.W*2),d0", "20 30 12 00", "an upper case size" },
		{ "move.l (a0,d1.L*2),d0", "20 30 1A 00", "an upper case long size: 0 001 1 01 0 00000000" },
		{ "move.l (8,%pc),%d0", "20 3A 00 08", "the program counter with a displacement" },
		{ "move.l 8(%pc),%d0", "20 3A 00 08", "the same, the displacement first" },
		{ "move.l 8(%pc,%d1.w),%d0", "20 3B 10 08", "the program counter with an index" },
		{ "move.l (%pc,%d1.w),%d0", "20 3B 10 00", "the program counter with an index and no displacement" },
		{ "move.l -(%sp),%d0", "20 27", "0010 000 000 100 111" },
		{ "move.l -(sp),d0", "20 27", "bare" },
		{ "move.l #-1,%d0", "20 3C FF FF FF FF", "a negative immediate" },
		{ "move.l #0x10,%d0", "20 3C 00 00 00 10", "a hexadecimal immediate" },
		{ "move.l #(1+2)*3,%d0", "20 3C 00 00 00 09", "an expression" },
		{ "move.l #4294967295,%d0", "20 3C FF FF FF FF", "the largest long immediate" },
		{ "move.l #-2147483648,%d0", "20 3C 80 00 00 00", "the smallest long immediate" },
		{ "move.w #65535,%d0", "30 3C FF FF", "the largest word immediate" },
		{ "move.w #-32768,%d0", "30 3C 80 00", "the smallest word immediate" },
		{ "move.l -4(%a6),%d0", "20 2E FF FC", "a negative displacement" },
		{ "move.l 0x7fff(%a0),%d0", "20 28 7F FF", "the largest 16-bit displacement" },
		{ "move.l -32768(%a0),%d0", "20 28 80 00", "the smallest 16-bit displacement" },
		{ "move.l 32767:w,%d0", "20 38 7F FF", "the largest short address" },
		{ "move.l -32768:w,%d0", "20 38 80 00", "the smallest short address" },
		{ "move.l 4294967295,%d0", "20 39 FF FF FF FF", "the largest long address" },
		{ "move.l 0x1000:L,%d0", "20 39 00 00 10 00", "an upper case suffix" },
		{ "move.l 0x1000:W,%d0", "20 38 10 00", "an upper case suffix" },
		{ "movem.l d2-d5,-(sp)", "48 E7 3C 00", "a list written without the percent sign" },
		{ "movem.l %d0/%d2,-(%sp)", "48 E7 A0 00", "d0 and d2 are bits 0 and 2, reversed to 15 and 13" },
		{ "movem.l %a0/%d7,(%a1)", "48 D1 01 80", "d7 is bit 7 and a0 is bit 8" },
		{ "movem.l %d1-%d1,(%a0)", "48 D0 00 02", "a range of one register" },
		{ "movem.l %d0-%d7,(%a0)", "48 D0 00 FF", "the data registers" },
		{ "movem.l %a0-%a7,(%a0)", "48 D0 FF 00", "the address registers" },
		{ "movem.l %a5-%a7/%d0,(%a0)", "48 D0 E0 01", "bits 13 to 15 and 0" },
		{ "movem.l (%a0),%a2-%sp", "4C D0 FC 00", "mem to reg: bits 10 to 15" },
		{ "muls.l %d1,%d0:%d2", "4C 01 2C 00", "Dh is the first register written, Dl the second: 0x2000 | 0x0800 | 0x0400 | 0" },
		{ "mulu.l %d1,%d0:%d2", "4C 01 24 00", "unsigned" },
		{ "move.l (%a0)+,(%a1)+ | a comment", "22 D8", "a comment after the operands" },
		{ "MOVE.L %A1,%D2", "24 09", "an upper case A in a register and a mnemonic: 0010 010 000 001 001" },
		{ "ADD.L %D1,%D0", "D0 81", "an upper case A in a mnemonic" },
		{ "move.l -2147483648,%d0", "20 39 80 00 00 00", "the smallest long address" },
		{ "move.l 0xFFFFFFFF,%d0", "20 39 FF FF FF FF", "the largest long address" },
		{ "addx.w -(%sp),-(%a0)", "D1 4F", "1101 000 1 01 00 1 111: the source is a7" },
		{ "move.l 8(%a6,%d1.l*1),%d0", "20 36 18 08", "a scale of 1 written" }
	};
	unsigned index;

	/* Each text assembles to its bytes. */
	for (index = 0;
	     index < ZC_COUNTOF(parse_vectors);
	     index++)
		check_vector(&parse_vectors[index]);
}

/* Checks the relocations the encoder leaves. */
static void
test_enc_relocs(void)
{
	unsigned index;

	/* Each text assembles to its bytes and relocations. */
	for (index = 0;
	     index < ZC_COUNTOF(reloc_vectors);
	     index++)
		check_reloc_vector(&reloc_vectors[index]);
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
	zc_diag_init(&diag, "test_m68k_enc", diagnostic_stream);
	memset(&ctx, 0, sizeof(ctx));
	ctx.diag = &diag;
	memset(&fixup, 0, sizeof(fixup));

	/* Each case: the status, and the bytes of the field after a write or the untouched field after a refusal. */
	for (index = 0;
	     index < ZC_COUNTOF(fixup_cases);
	     index++) {
		memset(place, 0xAA, sizeof(place));
		fixup.reloc_type = fixup_cases[index].type;
		fixup.size = fixup_cases[index].size;
		fixup.flags = fixup_cases[index].flags;
		status = test_ops.apply_fixup(&ctx, &fixup, place, fixup_cases[index].value);
		sprintf(text, "type %u size %u flags %u value %ld", (unsigned)fixup_cases[index].type, fixup_cases[index].size, fixup_cases[index].flags, (long)fixup_cases[index].value);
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

	/* Data fields are written through the same hook, big endian, with their ranges. */
	check_expected_text(".long 5\n.long -1\n.short 65535\n.byte 255\n.byte -128",
		(const unsigned char *)"\x00\x00\x00\x05\xFF\xFF\xFF\xFF\xFF\xFF\xFF\x80", 12);
	check_expected_text(".long 0xffffffff\n.short -32768\n.byte 0",
		(const unsigned char *)"\xFF\xFF\xFF\xFF\x80\x00\x00", 7);
	check_expected_text(".long 0x12345678\n.short 0x1234", (const unsigned char *)"\x12\x34\x56\x78\x12\x34", 6);
	check_rejected(".byte 256");
	check_rejected(".byte -129");
	check_rejected(".short 65536");
	check_rejected(".short -32769");
	check_rejected(".long 4294967296");
	check_rejected(".long -2147483649");

	/* A constant in an instruction field is checked by the same hook. */
	check_rejected("move.l #4294967296,%d0");
	check_rejected("move.w #65536,%d0");
}

/* Checks the branches the encoder resolves itself: a constant target is the distance from the start of the instruction. */
static void
test_enc_targets(void)
{
	struct m68k_asm_inst inst;
	struct m68k_encoded encoded;
	const char *message;
	int status;

	/* An 8-bit branch to a distance of 4 has the displacement 2. */
	make_inst(&inst, "bra", M68K_SIZE_S, 1, op_kind(M68K_OPD_TARGET, 0, 4), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.word_count, 1);
	CHECK_U64(encoded.words[0], 0x6002);
	CHECK_U64(encoded.fixup_count, 0);

	/* The ends of the short range: 127 (distance 129) and -128 (distance -126). */
	make_inst(&inst, "bne", M68K_SIZE_B, 1, op_kind(M68K_OPD_TARGET, 0, 129), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[0], 0x667F);
	make_inst(&inst, "bne", M68K_SIZE_B, 1, op_kind(M68K_OPD_TARGET, 0, -126), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[0], 0x6680);

	/* The markers 0 and -1 and the values beyond the range are refused. */
	make_inst(&inst, "bra", M68K_SIZE_S, 1, op_kind(M68K_OPD_TARGET, 0, 2), op_none());
	check_error(&inst, "branch displacement out of range for an 8-bit branch");
	make_inst(&inst, "bra", M68K_SIZE_S, 1, op_kind(M68K_OPD_TARGET, 0, 1), op_none());
	check_error(&inst, "branch displacement out of range for an 8-bit branch");
	make_inst(&inst, "bra", M68K_SIZE_S, 1, op_kind(M68K_OPD_TARGET, 0, 130), op_none());
	check_error(&inst, "branch displacement out of range for an 8-bit branch");
	make_inst(&inst, "bra", M68K_SIZE_S, 1, op_kind(M68K_OPD_TARGET, 0, -127), op_none());
	check_error(&inst, "branch displacement out of range for an 8-bit branch");

	/* The word form is the default: operation word with 0, then the displacement. */
	make_inst(&inst, "beq", M68K_SIZE_NONE, 1, op_kind(M68K_OPD_TARGET, 0, 6), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.word_count, 2);
	CHECK_U64(encoded.words[0], 0x6700);
	CHECK_U64(encoded.words[1], 0x0004);
	make_inst(&inst, "bra", M68K_SIZE_W, 1, op_kind(M68K_OPD_TARGET, 0, -32766), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[1], 0x8000);
	make_inst(&inst, "bra", M68K_SIZE_W, 1, op_kind(M68K_OPD_TARGET, 0, 32770), op_none());
	check_error(&inst, "branch displacement out of range");
	make_inst(&inst, "bra", M68K_SIZE_W, 1, op_kind(M68K_OPD_TARGET, 0, -32767), op_none());
	check_error(&inst, "branch displacement out of range");

	/* The long form: 0xFF in the low byte and a 32-bit displacement. */
	make_inst(&inst, "bsr", M68K_SIZE_L, 1, op_kind(M68K_OPD_TARGET, 0, 100), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.word_count, 3);
	CHECK_U64(encoded.words[0], 0x61FF);
	CHECK_U64(encoded.words[1], 0x0000);
	CHECK_U64(encoded.words[2], 0x0062);
	make_inst(&inst, "bne", M68K_SIZE_L, 1, op_kind(M68K_OPD_TARGET, 0, -2), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[0], 0x66FF);
	CHECK_U64(encoded.words[1], 0xFFFF);
	CHECK_U64(encoded.words[2], 0xFFFC);
	make_inst(&inst, "bra", M68K_SIZE_L, 1, op_kind(M68K_OPD_TARGET, 0, 2147483650), op_none());
	check_error(&inst, "branch displacement out of range");
	make_inst(&inst, "bra", M68K_SIZE_L, 1, op_kind(M68K_OPD_TARGET, 0, 2147483649), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[1], 0x7FFF);
	CHECK_U64(encoded.words[2], 0xFFFF);
	make_inst(&inst, "bra", M68K_SIZE_L, 1, op_kind(M68K_OPD_TARGET, 0, -2147483646), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[1], 0x8000);
	CHECK_U64(encoded.words[2], 0x0000);
	make_inst(&inst, "bra", M68K_SIZE_L, 1, op_kind(M68K_OPD_TARGET, 0, -2147483647), op_none());
	check_error(&inst, "branch displacement out of range");
	make_inst(&inst, "bra", M68K_SIZE_W, 1, op_kind(M68K_OPD_TARGET, 0, 32769), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[1], 0x7FFF);

	/* A symbol in the target is a PC-relative fixup: 8, 16 or 32 bits, counted from the instruction plus 2. */
	make_inst(&inst, "bra", M68K_SIZE_S, 1, op_symbol(M68K_OPD_TARGET, 0, 7, 12), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.fixup_count, 1);
	CHECK_U64(encoded.fixups[0].offset, 1);
	CHECK_U64(encoded.fixups[0].size, 1);
	CHECK_I64(encoded.fixups[0].pc_relative, 1);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_68K_PC8);
	CHECK_I64(encoded.fixups[0].pc_bias, -1);
	CHECK_U64(encoded.fixups[0].expr.symbol, 7);
	CHECK_I64(encoded.fixups[0].expr.value, 12);
	make_inst(&inst, "bra", M68K_SIZE_W, 1, op_symbol(M68K_OPD_ABS_L, 0, 7, 0), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.word_count, 2);
	CHECK_U64(encoded.fixups[0].offset, 2);
	CHECK_U64(encoded.fixups[0].size, 2);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_68K_PC16);
	CHECK_I64(encoded.fixups[0].pc_bias, 0);
	make_inst(&inst, "bsr", M68K_SIZE_L, 1, op_symbol(M68K_OPD_TARGET, 0, 7, 0), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.word_count, 3);
	CHECK_U64(encoded.fixups[0].offset, 2);
	CHECK_U64(encoded.fixups[0].size, 4);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_68K_PC32);

	/* A constant absolute address is no distance: it is left to the assembler, which refuses it. */
	make_inst(&inst, "bra", M68K_SIZE_W, 1, op_kind(M68K_OPD_ABS_L, 0, 100), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.fixup_count, 1);
	check_rejected("bra.w 100");
}

/* Checks the fields of the fixups and the refusals of the encoder alone, with operands built by hand. */
static void
test_enc_api(void)
{
	struct m68k_asm_inst inst;
	struct m68k_encoded encoded;
	const char *message;
	int status;

	/* A PC-relative displacement with a symbol: the field is the extension word. */
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_symbol(M68K_OPD_PC_DISP, 0, 5, 3), op_dreg(0));
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.word_count, 2);
	CHECK_U64(encoded.words[0], 0x203A);
	CHECK_U64(encoded.words[1], 0);
	CHECK_U64(encoded.fixup_count, 1);
	CHECK_U64(encoded.fixups[0].offset, 2);
	CHECK_U64(encoded.fixups[0].size, 2);
	CHECK_I64(encoded.fixups[0].pc_relative, 1);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_68K_PC16);
	CHECK_I64(encoded.fixups[0].pc_bias, 0);
	CHECK_U64(encoded.fixups[0].expr.symbol, 5);
	CHECK_I64(encoded.fixups[0].expr.value, 3);

	/* A base displacement with a symbol is an absolute 16-bit field. */
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_symbol(M68K_OPD_DISP, 1, 5, 0), op_dreg(0));
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[0], 0x2029);
	CHECK_I64(encoded.fixups[0].pc_relative, 0);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_68K_16);

	/* A PC index with a symbol: a long base displacement, 2 bytes after the extension word that holds the program counter. */
	make_inst(&inst, "lea", M68K_SIZE_NONE, 2, op_symbol(M68K_OPD_PC_INDEX, 0, 6, 0), op_areg(0));
	inst.op[0].index_reg = 1;
	inst.op[0].index_size = 4;
	inst.op[0].scale = 1;
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.word_count, 4);
	CHECK_U64(encoded.words[0], 0x41FB);
	CHECK_U64(encoded.words[1], 0x1930);
	CHECK_U64(encoded.fixups[0].offset, 4);
	CHECK_U64(encoded.fixups[0].size, 4);
	CHECK_I64(encoded.fixups[0].pc_relative, 1);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_68K_PC32);
	CHECK_I64(encoded.fixups[0].pc_bias, 2);

	/* A word immediate with a symbol is an absolute 16-bit field. */
	make_inst(&inst, "move", M68K_SIZE_W, 2, op_symbol(M68K_OPD_IMM, 0, 8, 0), op_dreg(0));
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.fixups[0].offset, 2);
	CHECK_U64(encoded.fixups[0].size, 2);
	CHECK_I64(encoded.fixups[0].pc_relative, 0);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_68K_16);
	CHECK_I64(encoded.fixups[0].pc_bias, 0);

	/* A long base displacement of an address register mode is absolute and has no bias. */
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_symbol(M68K_OPD_INDEX, 0, 6, 0), op_dreg(0));
	inst.op[0].index_reg = 1;
	inst.op[0].index_size = 2;
	inst.op[0].scale = 1;
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.fixups[0].offset, 4);
	CHECK_I64(encoded.fixups[0].pc_relative, 0);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_68K_32);
	CHECK_I64(encoded.fixups[0].pc_bias, 0);

	/* Mnemonics at and beyond the size of the buffer the encoder folds them into are unknown, and none overruns it. */
	make_inst(&inst, "abcdefghijklmnopqrstuvw", M68K_SIZE_NONE, 0, op_none(), op_none());
	check_error(&inst, "unknown instruction");
	make_inst(&inst, "abcdefghijklmnopqrstuvwx", M68K_SIZE_NONE, 0, op_none(), op_none());
	check_error(&inst, "unknown instruction");
	make_inst(&inst, "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz", M68K_SIZE_NONE, 0, op_none(), op_none());
	check_error(&inst, "unknown instruction");

	/* A register number 8 in a register list operand of movem. */
	make_inst(&inst, "movem", M68K_SIZE_L, 2, op_areg(8), op_kind(M68K_OPD_IND, 0, 0));
	check_error(&inst, "movem needs a register list and a memory operand");
	make_inst(&inst, "movem", M68K_SIZE_L, 2, op_dreg(8), op_kind(M68K_OPD_IND, 0, 0));
	check_error(&inst, "movem needs a register list and a memory operand");

	/* A long immediate with a symbol and a long address with a symbol: two fixups, in the order of the words. */
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_symbol(M68K_OPD_IMM, 0, 8, 1), op_symbol(M68K_OPD_ABS_L, 0, 9, 2));
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.word_count, 5);
	CHECK_U64(encoded.words[0], 0x23FC);
	CHECK_U64(encoded.fixup_count, 2);
	CHECK_U64(encoded.fixups[0].offset, 2);
	CHECK_U64(encoded.fixups[0].size, 4);
	CHECK_U64(encoded.fixups[0].reloc_type, ZC_R_68K_32);
	CHECK_U64(encoded.fixups[0].expr.symbol, 8);
	CHECK_U64(encoded.fixups[1].offset, 6);
	CHECK_U64(encoded.fixups[1].expr.symbol, 9);

	/* An expression with only a subtracted symbol also holds a symbol. */
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_imm(4), op_dreg(0));
	inst.op[0].expr.is_constant = 0;
	inst.op[0].expr.minus_symbol = 3;
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.fixup_count, 1);

	/* A constant marked with a symbol number zero is a constant. */
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_imm(4), op_dreg(0));
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.fixup_count, 0);
	CHECK_U64(encoded.words[2], 4);

	/* A PC-relative operand of movem and of the long multiply counts from its own extension word. */
	make_inst(&inst, "movem", M68K_SIZE_L, 2, op_symbol(M68K_OPD_PC_DISP, 0, 4, 0), op_list(0x0001));
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[0], 0x4CFA);
	CHECK_U64(encoded.words[1], 0x0001);
	CHECK_U64(encoded.fixups[0].offset, 4);
	CHECK_I64(encoded.fixups[0].pc_bias, 0);
	make_inst(&inst, "muls", M68K_SIZE_L, 2, op_symbol(M68K_OPD_PC_DISP, 0, 4, 0), op_dreg(0));
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.word_count, 3);
	CHECK_U64(encoded.words[0], 0x4C3A);
	CHECK_U64(encoded.words[1], 0x0800);
	CHECK_U64(encoded.fixups[0].offset, 4);
	CHECK_I64(encoded.fixups[0].pc_bias, 0);

	/* Register pairs and register lists by hand. */
	make_inst(&inst, "muls", M68K_SIZE_L, 2, op_dreg(1), op_pair(2, 3));
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[0], 0x4C01);
	CHECK_U64(encoded.words[1], 0x3C02);
	make_inst(&inst, "divsl", M68K_SIZE_L, 2, op_dreg(1), op_pair(2, 3));
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[0], 0x4C41);
	CHECK_U64(encoded.words[1], 0x3802);
	make_inst(&inst, "divsl", M68K_SIZE_NONE, 2, op_dreg(1), op_pair(2, 2));
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[1], 0x2802);

	/* A mnemonic in either case. */
	make_inst(&inst, "BEQ", M68K_SIZE_W, 1, op_symbol(M68K_OPD_TARGET, 0, 1, 0), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[0], 0x6700);
	make_inst(&inst, "SEQ", M68K_SIZE_NONE, 1, op_dreg(2), op_none());
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_U64(encoded.words[0], 0x57C2);

	/* The messages of the refusals. */
	make_inst(&inst, "nop", M68K_SIZE_NONE, 1, op_dreg(0), op_none());
	check_error(&inst, "wrong number of operands");
	make_inst(&inst, "frobnicate", M68K_SIZE_NONE, 0, op_none(), op_none());
	check_error(&inst, "unknown instruction");
	make_inst(&inst, "bt", M68K_SIZE_NONE, 1, op_symbol(M68K_OPD_TARGET, 0, 1, 0), op_none());
	check_error(&inst, "unknown instruction");
	make_inst(&inst, "bf", M68K_SIZE_NONE, 1, op_symbol(M68K_OPD_TARGET, 0, 1, 0), op_none());
	check_error(&inst, "unknown instruction");
	make_inst(&inst, "", M68K_SIZE_NONE, 0, op_none(), op_none());
	check_error(&inst, "unknown instruction");
	make_inst(&inst, "move", M68K_SIZE_X, 2, op_dreg(0), op_dreg(1));
	check_error(&inst, "invalid operand size");
	make_inst(&inst, "swap", M68K_SIZE_L, 1, op_dreg(0), op_none());
	check_error(&inst, "invalid operand size for this instruction");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_dreg(0), op_imm(4));
	check_error(&inst, "invalid operand for this instruction");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_dreg(8), op_dreg(1));
	check_error(&inst, "bad register number");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_dreg(0), op_areg(9));
	check_error(&inst, "bad register number");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_kind(M68K_OPD_FREG, 0, 0), op_dreg(1));
	check_error(&inst, "invalid operand for this instruction");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_list(3), op_dreg(1));
	check_error(&inst, "invalid operand for this instruction");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_pair(1, 2), op_dreg(1));
	check_error(&inst, "invalid operand for this instruction");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_none(), op_dreg(1));
	check_error(&inst, "invalid operand for this instruction");
	make_inst(&inst, "moveq", M68K_SIZE_NONE, 2, op_imm(200), op_dreg(1));
	check_error(&inst, "moveq value out of range");
	make_inst(&inst, "addq", M68K_SIZE_L, 2, op_imm(9), op_dreg(1));
	check_error(&inst, "the quick value must be from 1 to 8");
	make_inst(&inst, "trap", M68K_SIZE_NONE, 1, op_imm(16), op_none());
	check_error(&inst, "the trap vector must be from 0 to 15");
	make_inst(&inst, "move", M68K_SIZE_B, 2, op_imm(300), op_dreg(1));
	check_error(&inst, "immediate value out of range for a byte");
	make_inst(&inst, "move", M68K_SIZE_W, 2, op_imm(70000), op_dreg(1));
	check_error(&inst, "immediate value out of range for a word");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_imm(4294967296), op_dreg(1));
	check_error(&inst, "immediate value out of range for a long word");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_kind(M68K_OPD_DISP, 1, 40000), op_dreg(1));
	check_error(&inst, "displacement or address does not fit in 16 bits");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_kind(M68K_OPD_ABS_L, 0, 4294967296), op_dreg(1));
	check_error(&inst, "address or displacement does not fit in 32 bits");
	make_inst(&inst, "move", M68K_SIZE_B, 2, op_symbol(M68K_OPD_IMM, 0, 1, 0), op_dreg(1));
	check_error(&inst, "a byte immediate cannot hold a symbol");

	/* The two fixups of an immediate and an address are both absolute. */
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_symbol(M68K_OPD_IMM, 0, 8, 1), op_symbol(M68K_OPD_ABS_L, 0, 9, 2));
	status = m68k_encode(&inst, &encoded, &message);
	CHECK_I64(status, 0);
	CHECK_I64(encoded.fixups[0].pc_relative, 0);
	CHECK_I64(encoded.fixups[1].pc_relative, 0);
	CHECK_I64(encoded.fixups[0].pc_bias, 0);
	CHECK_I64(encoded.fixups[1].pc_bias, 0);

	/* A data register source of a memory destination that is no data register. */
	make_inst(&inst, "and", M68K_SIZE_L, 2, op_dreg(8), op_kind(M68K_OPD_IND, 0, 0));
	check_error(&inst, "invalid operands for this instruction");
	make_inst(&inst, "add", M68K_SIZE_L, 2, op_areg(0), op_kind(M68K_OPD_IND, 0, 0));
	check_error(&inst, "invalid operands for this instruction");
	make_inst(&inst, "eor", M68K_SIZE_L, 2, op_dreg(8), op_kind(M68K_OPD_IND, 0, 0));
	check_error(&inst, "the source of eor must be a data register");

	/* A modifier has no meaning on this target, whichever operand it is on. */
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_imm(5), op_dreg(0));
	inst.op[0].expr.modifier = 1;
	check_error(&inst, "relocation modifier not allowed");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_kind(M68K_OPD_DISP, 1, 5), op_dreg(0));
	inst.op[0].expr.modifier = 1;
	check_error(&inst, "relocation modifier not allowed");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_kind(M68K_OPD_ABS_W, 0, 5), op_dreg(0));
	inst.op[0].expr.modifier = 1;
	check_error(&inst, "relocation modifier not allowed");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_kind(M68K_OPD_ABS_L, 0, 5), op_dreg(0));
	inst.op[0].expr.modifier = 1;
	check_error(&inst, "relocation modifier not allowed");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_kind(M68K_OPD_PC_DISP, 0, 5), op_dreg(0));
	inst.op[0].expr.modifier = 1;
	check_error(&inst, "relocation modifier not allowed");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_index(M68K_OPD_INDEX, 0, 5, 1, 2, 1), op_dreg(0));
	inst.op[0].expr.modifier = 1;
	check_error(&inst, "relocation modifier not allowed");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_index(M68K_OPD_PC_INDEX, 0, 500, 1, 2, 1), op_dreg(0));
	inst.op[0].expr.modifier = 1;
	check_error(&inst, "relocation modifier not allowed");

	/* A modifier has no meaning on this target. */
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_symbol(M68K_OPD_ABS_L, 0, 1, 0), op_dreg(1));
	inst.op[0].expr.modifier = 1;
	check_error(&inst, "relocation modifier not allowed");
	make_inst(&inst, "bra", M68K_SIZE_W, 1, op_symbol(M68K_OPD_TARGET, 0, 1, 0), op_none());
	inst.op[0].expr.modifier = 1;
	check_error(&inst, "relocation modifier not allowed");

	/* An index built by hand with a bad register, size or scale. */
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_index(M68K_OPD_INDEX, 0, 0, 16, 2, 1), op_dreg(1));
	check_error(&inst, "bad index register");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_index(M68K_OPD_INDEX, 0, 0, 1, 3, 1), op_dreg(1));
	check_error(&inst, "the index size must be .w or .l");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_index(M68K_OPD_INDEX, 0, 0, 1, 2, 3), op_dreg(1));
	check_error(&inst, "the scale must be 1, 2, 4 or 8");
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_index(M68K_OPD_INDEX, 8, 0, 1, 2, 1), op_dreg(1));
	check_error(&inst, "bad register number");

	/* movem with floating point registers in the list. */
	make_inst(&inst, "movem", M68K_SIZE_L, 2, op_list(0x10000), op_kind(M68K_OPD_IND, 0, 0));
	check_error(&inst, "movem takes data and address registers only");
	make_inst(&inst, "movem", M68K_SIZE_L, 2, op_dreg(0), op_dreg(1));
	check_error(&inst, "movem needs a register list and a memory operand");
	make_inst(&inst, "movem", M68K_SIZE_L, 2, op_list(1), op_list(2));
	check_error(&inst, "movem needs a register list and a memory operand");

	/* A register pair for a 64-bit product or dividend must name two registers. */
	make_inst(&inst, "muls", M68K_SIZE_L, 2, op_dreg(1), op_pair(2, 2));
	check_error(&inst, "the two registers of a 64-bit product must differ");
	make_inst(&inst, "divs", M68K_SIZE_L, 2, op_dreg(1), op_pair(2, 2));
	check_error(&inst, "the two registers of a 64-bit dividend must differ");
	make_inst(&inst, "divsl", M68K_SIZE_L, 2, op_dreg(1), op_dreg(2));
	check_error(&inst, "divsl and divul need a register pair");
	make_inst(&inst, "muls", M68K_SIZE_L, 2, op_dreg(1), op_areg(2));
	check_error(&inst, "the destination must be a data register or a register pair");

	/* An instruction refused after some words were written leaves none behind (check_error looks at the counts). */
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_symbol(M68K_OPD_IMM, 0, 1, 0), op_kind(M68K_OPD_DISP, 1, 40000));
	check_error(&inst, "displacement or address does not fit in 16 bits");
}

/* Checks the canonical text of instructions against the rules of the text. */
static void
test_enc_format(void)
{
	struct m68k_asm_inst inst;
	struct m68k_asm_operand none;
	char text[TEXT_SIZE];
	char small[8];
	int status;

	none = op_none();

	/* Registers: the stack pointer is %sp, the others by number. */
	check_format("move", M68K_SIZE_L, 2, op_dreg(1), op_dreg(2), "move.l\t%d1, %d2", 1);
	check_format("move", M68K_SIZE_L, 2, op_areg(7), op_areg(2), "move.l\t%sp, %a2", 1);
	check_format("move", M68K_SIZE_L, 2, op_areg(6), op_dreg(0), "move.l\t%a6, %d0", 1);
	check_format("movea", M68K_SIZE_W, 2, op_dreg(0), op_areg(1), "movea.w\t%d0, %a1", 1);

	/* A missing suffix of an instruction that has a size is written as the word size. */
	check_format("move", M68K_SIZE_NONE, 2, op_dreg(1), op_dreg(2), "move.w\t%d1, %d2", 1);
	check_format("clr", M68K_SIZE_NONE, 1, op_dreg(1), none, "clr.w\t%d1", 1);
	check_format("divsl", M68K_SIZE_NONE, 2, op_dreg(1), op_pair(2, 0), "divsl.l\t%d1, %d2:%d0", 1);
	check_format("extb", M68K_SIZE_NONE, 1, op_dreg(1), none, "extb.l\t%d1", 1);
	check_format("link", M68K_SIZE_NONE, 2, op_areg(6), op_imm(-8), "link.w\t%a6, #-8", 1);

	/* Instructions with no size are written without a suffix. */
	check_format("moveq", M68K_SIZE_NONE, 2, op_imm(80), op_dreg(0), "moveq\t#80, %d0", 1);
	check_format("swap", M68K_SIZE_NONE, 1, op_dreg(3), none, "swap\t%d3", 1);
	check_format("lea", M68K_SIZE_NONE, 2, op_kind(M68K_OPD_DISP, 2, 4), op_areg(3), "lea\t4(%a2), %a3", 1);
	check_format("lea", M68K_SIZE_L, 2, op_kind(M68K_OPD_DISP, 2, 4), op_areg(3), "lea\t4(%a2), %a3", 1);
	check_format("pea", M68K_SIZE_NONE, 1, op_kind(M68K_OPD_IND, 0, 0), none, "pea\t(%a0)", 1);
	check_format("unlk", M68K_SIZE_NONE, 1, op_areg(6), none, "unlk\t%a6", 1);
	check_format("jsr", M68K_SIZE_NONE, 1, op_kind(M68K_OPD_IND, 0, 0), none, "jsr\t(%a0)", 1);
	check_format("jmp", M68K_SIZE_NONE, 1, op_kind(M68K_OPD_IND, 1, 0), none, "jmp\t(%a1)", 1);
	check_format("trap", M68K_SIZE_NONE, 1, op_imm(15), none, "trap\t#15", 1);
	check_format("seq", M68K_SIZE_NONE, 1, op_dreg(0), none, "seq\t%d0", 1);
	check_format("sne", M68K_SIZE_B, 1, op_dreg(0), none, "sne\t%d0", 1);
	check_format("rts", M68K_SIZE_NONE, 0, none, none, "rts", 1);
	check_format("nop", M68K_SIZE_NONE, 0, none, none, "nop", 1);
	check_format("illegal", M68K_SIZE_NONE, 0, none, none, "illegal", 1);

	/* Immediates are signed numbers of the size of the operation. */
	check_format("move", M68K_SIZE_B, 2, op_imm(255), op_kind(M68K_OPD_IND, 0, 0), "move.b\t#-1, (%a0)", 1);
	check_format("andi", M68K_SIZE_W, 2, op_imm(65535), op_dreg(0), "andi.w\t#-1, %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_imm(4294967295), op_dreg(0), "move.l\t#-1, %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_imm(5), op_dreg(0), "move.l\t#5, %d0", 1);
	check_format("addq", M68K_SIZE_L, 2, op_imm(8), op_areg(7), "addq.l\t#8, %sp", 1);
	check_format("lsl", M68K_SIZE_L, 2, op_imm(2), op_dreg(0), "lsl.l\t#2, %d0", 1);
	check_format("lsl", M68K_SIZE_L, 2, op_dreg(2), op_dreg(3), "lsl.l\t%d2, %d3", 1);
	check_format("lsl", M68K_SIZE_NONE, 1, op_kind(M68K_OPD_IND, 0, 0), none, "lsl.w\t(%a0)", 1);
	check_format("moveq", M68K_SIZE_NONE, 2, op_imm(-128), op_dreg(7), "moveq\t#-128, %d7", 1);

	/* Memory operands. */
	check_format("move", M68K_SIZE_L, 2, op_kind(M68K_OPD_IND, 2, 0), op_dreg(2), "move.l\t(%a2), %d2", 1);
	check_format("move", M68K_SIZE_L, 2, op_kind(M68K_OPD_POSTINC, 0, 0), op_kind(M68K_OPD_POSTINC, 1, 0), "move.l\t(%a0)+, (%a1)+", 1);
	check_format("move", M68K_SIZE_L, 2, op_dreg(0), op_kind(M68K_OPD_PREDEC, 7, 0), "move.l\t%d0, -(%sp)", 1);
	check_format("move", M68K_SIZE_L, 2, op_kind(M68K_OPD_DISP, 6, 8), op_dreg(0), "move.l\t8(%a6), %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_dreg(0), op_kind(M68K_OPD_DISP, 6, -4), "move.l\t%d0, -4(%a6)", 1);
	check_format("move", M68K_SIZE_L, 2, op_kind(M68K_OPD_DISP, 0, 0), op_dreg(0), "move.l\t0(%a0), %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_kind(M68K_OPD_DISP, 0, 1000), op_dreg(0), "move.l\t1000(%a0), %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_kind(M68K_OPD_PC_DISP, 0, -1000), op_dreg(0), "move.l\t-1000(%pc), %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_index(M68K_OPD_INDEX, 0, 8, 1, 4, 4), op_dreg(0), "move.l\t(8,%a0,%d1.l*4), %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_index(M68K_OPD_INDEX, 3, 0, 8, 2, 1), op_dreg(0), "move.l\t(0,%a3,%a0.w*1), %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_index(M68K_OPD_INDEX, 3, 1000, 15, 4, 8), op_dreg(0), "move.l\t(1000,%a3,%sp.l*8), %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_kind(M68K_OPD_PC_DISP, 0, 8), op_dreg(0), "move.l\t8(%pc), %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_index(M68K_OPD_PC_INDEX, 0, 8, 1, 2, 2), op_dreg(0), "move.l\t(8,%pc,%d1.w*2), %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_kind(M68K_OPD_ABS_W, 0, 4096), op_dreg(0), "move.l\t4096:w, %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_kind(M68K_OPD_ABS_W, 0, -2), op_dreg(0), "move.l\t-2:w, %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_kind(M68K_OPD_ABS_L, 0, 305419896), op_dreg(0), "move.l\t305419896, %d0", 1);
	check_format("move", M68K_SIZE_L, 2, op_kind(M68K_OPD_ABS_L, 0, 4294901760), op_dreg(0), "move.l\t-65536, %d0", 1);

	/* Register lists: a run of two or more neighbours is a range, the files do not join, a7 is %sp. */
	check_format("movem", M68K_SIZE_L, 2, op_list(0x003C), op_kind(M68K_OPD_PREDEC, 7, 0), "movem.l\t%d2-%d5, -(%sp)", 1);
	check_format("movem", M68K_SIZE_L, 2, op_kind(M68K_OPD_POSTINC, 7, 0), op_list(0x003C), "movem.l\t(%sp)+, %d2-%d5", 1);
	check_format("movem", M68K_SIZE_L, 2, op_list(0x7F7F), op_kind(M68K_OPD_IND, 0, 0), "movem.l\t%d0-%d6/%a0-%a6, (%a0)", 1);
	check_format("movem", M68K_SIZE_L, 2, op_list(0x510F), op_kind(M68K_OPD_IND, 0, 0), "movem.l\t%d0-%d3/%a0/%a4/%a6, (%a0)", 1);
	check_format("movem", M68K_SIZE_W, 2, op_list(0xC0FF), op_kind(M68K_OPD_IND, 0, 0), "movem.w\t%d0-%d7/%a6-%sp, (%a0)", 1);
	check_format("movem", M68K_SIZE_L, 2, op_list(0xFFFF), op_kind(M68K_OPD_IND, 0, 0), "movem.l\t%d0-%d7/%a0-%sp, (%a0)", 1);
	check_format("movem", M68K_SIZE_L, 2, op_list(0x0001), op_kind(M68K_OPD_IND, 0, 0), "movem.l\t%d0, (%a0)", 1);
	check_format("movem", M68K_SIZE_L, 2, op_list(0x00FF0000), op_kind(M68K_OPD_IND, 0, 0), "movem.l\t%fp0-%fp7, (%a0)", 0);

	/* Lists of one register in each file, including the last register of each. */
	check_format("movem", M68K_SIZE_L, 2, op_list(0x80), op_kind(M68K_OPD_IND, 0, 0), "movem.l\t%d7, (%a0)", 1);
	check_format("movem", M68K_SIZE_L, 2, op_list(0x8000), op_kind(M68K_OPD_IND, 0, 0), "movem.l\t%sp, (%a0)", 1);
	check_format("movem", M68K_SIZE_L, 2, op_list(0x00800000), op_kind(M68K_OPD_IND, 0, 0), "movem.l\t%fp7, (%a0)", 0);
	check_format("movem", M68K_SIZE_L, 2, op_list(0x00000180), op_kind(M68K_OPD_IND, 0, 0), "movem.l\t%d7/%a0, (%a0)", 1);

	/* Expressions with a subtracted symbol and a negative constant. */
	inst.op[0] = op_symbol(M68K_OPD_IMM, 0, 5, 0);
	inst.op[0].expr.minus_symbol = 3;
	check_format("move", M68K_SIZE_L, 2, inst.op[0], op_dreg(0), "move.l\t#sym5-sym3, %d0", 0);
	inst.op[0].expr.value = -8;
	check_format("move", M68K_SIZE_L, 2, inst.op[0], op_dreg(0), "move.l\t#sym5-sym3-8, %d0", 0);
	inst.op[0].expr.symbol = 0;
	inst.op[0].expr.value = 4;
	check_format("move", M68K_SIZE_L, 2, inst.op[0], op_dreg(0), "move.l\t#-sym3+4, %d0", 0);

	/* Register pairs. */
	check_format("muls", M68K_SIZE_L, 2, op_kind(M68K_OPD_IND, 0, 0), op_pair(3, 4), "muls.l\t(%a0), %d3:%d4", 1);
	check_format("divs", M68K_SIZE_L, 2, op_dreg(5), op_pair(6, 7), "divs.l\t%d5, %d6:%d7", 1);
	check_format("divul", M68K_SIZE_L, 2, op_dreg(1), op_pair(2, 3), "divul.l\t%d1, %d2:%d3", 1);

	/* Branch targets: .+N and .-N, the suffix always written. */
	check_format("bra", M68K_SIZE_S, 1, op_kind(M68K_OPD_TARGET, 0, 4), none, "bra.s\t.+4", 1);
	check_format("bra", M68K_SIZE_B, 1, op_kind(M68K_OPD_TARGET, 0, 4), none, "bra.s\t.+4", 1);
	check_format("bra", M68K_SIZE_NONE, 1, op_kind(M68K_OPD_TARGET, 0, -2), none, "bra.w\t.-2", 1);
	check_format("beq", M68K_SIZE_L, 1, op_kind(M68K_OPD_TARGET, 0, 6), none, "beq.l\t.+6", 1);
	check_format("bsr", M68K_SIZE_W, 1, op_kind(M68K_OPD_TARGET, 0, 2), none, "bsr.w\t.+2", 1);
	check_format("bsr", M68K_SIZE_W, 1, op_kind(M68K_OPD_TARGET, 0, 0), none, "bsr.w\t.+0", 1);

	/* A symbol is written sym<id>, with its constant. */
	check_format("move", M68K_SIZE_L, 2, op_symbol(M68K_OPD_IMM, 0, 5, 4), op_dreg(0), "move.l\t#sym5+4, %d0", 0);
	check_format("move", M68K_SIZE_L, 2, op_symbol(M68K_OPD_ABS_L, 0, 5, 0), op_dreg(0), "move.l\tsym5, %d0", 0);
	check_format("move", M68K_SIZE_L, 2, op_symbol(M68K_OPD_DISP, 1, 5, -8), op_dreg(0), "move.l\tsym5-8(%a1), %d0", 0);
	check_format("bra", M68K_SIZE_W, 1, op_symbol(M68K_OPD_TARGET, 0, 5, 0), none, "bra.w\tsym5", 0);

	/* An instruction the encoder does not know keeps the size suffix it has. */
	check_format("fmove", M68K_SIZE_D, 2, op_kind(M68K_OPD_FREG, 0, 0), op_kind(M68K_OPD_FREG, 1, 0), "fmove.d\t%fp0, %fp1", 0);
	check_format("fmove", M68K_SIZE_NONE, 2, op_kind(M68K_OPD_FPCR, 0, 0), op_dreg(1), "fmove\t%fpcr, %d1", 0);

	/* A text that does not fit the buffer is refused, whatever part does not fit. */
	make_inst(&inst, "move", M68K_SIZE_L, 2, op_dreg(0), op_dreg(1));
	status = m68k_format_inst(&inst, small, 0);
	CHECK_I64(status, -1);
	status = m68k_format_inst(&inst, small, 4);
	CHECK_I64(status, -1);
	status = m68k_format_inst(&inst, small, 7);
	CHECK_I64(status, -1);
	status = m68k_format_inst(&inst, small, 8);
	CHECK_I64(status, -1);
	status = m68k_format_inst(&inst, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, "move.l\t%d0, %d1");
	status = m68k_format_inst(&inst, small, 5);
	CHECK_I64(status, -1);
}

/* Checks the padding, the data relocations, the modifier names and the directive hook. */
static void
test_enc_hooks(void)
{
	struct as_ctx ctx;
	struct zc_diag diag;
	unsigned char place[8];
	unsigned char expected[8];
	unsigned count;
	int status;

	/* The padding of code is the nop word, big endian, and an odd size cannot be filled. */
	memset(place, 0, sizeof(place));
	status = test_ops.fill_code(place, 8);
	CHECK_I64(status, 0);
	check_bytes("fill_code 8", place, 8, (const unsigned char *)"\x4E\x71\x4E\x71\x4E\x71\x4E\x71", 8);
	memset(place, 0, sizeof(place));
	status = test_ops.fill_code(place, 2);
	CHECK_I64(status, 0);
	check_bytes("fill_code 2", place, 8, (const unsigned char *)"\x4E\x71\x00\x00\x00\x00\x00\x00", 8);
	status = test_ops.fill_code(place, 0);
	CHECK_I64(status, 0);
	status = test_ops.fill_code(place, 3);
	CHECK_I64(status, -1);
	status = test_ops.fill_code(place, 1);
	CHECK_I64(status, -1);
	check_expected_text("nop\n.balign 4\nnop", (const unsigned char *)"\x4E\x71\x4E\x71\x4E\x71", 6);
	memset(expected, 0, sizeof(expected));

	/* The relocation of a data directive by size, PC-relative or not. */
	CHECK_U64(test_ops.data_reloc(4, 0, 0), ZC_R_68K_32);
	CHECK_U64(test_ops.data_reloc(4, 1, 0), ZC_R_68K_PC32);
	CHECK_U64(test_ops.data_reloc(2, 0, 0), ZC_R_68K_16);
	CHECK_U64(test_ops.data_reloc(2, 1, 0), ZC_R_68K_PC16);
	CHECK_U64(test_ops.data_reloc(1, 0, 0), ZC_R_68K_8);
	CHECK_U64(test_ops.data_reloc(1, 1, 0), ZC_R_68K_PC8);
	CHECK_U64(test_ops.data_reloc(8, 0, 0), 0);
	CHECK_U64(test_ops.data_reloc(8, 1, 0), 0);
	CHECK_U64(test_ops.data_reloc(3, 0, 0), 0);
	CHECK_U64(test_ops.data_reloc(0, 0, 0), 0);
	CHECK_U64(test_ops.data_reloc(4, 0, 1), 0);
	CHECK_U64(test_ops.data_reloc(4, 1, 1), 0);

	/* No name is a modifier of this target. */
	CHECK_U64(test_ops.modifier("PLT"), 0);
	CHECK_U64(test_ops.modifier("plt"), 0);
	CHECK_U64(test_ops.modifier("GOT"), 0);
	CHECK_U64(test_ops.modifier(""), 0);

	/* No directive is this target's: the core handles them all and no error is written. */
	open_diagnostic_stream();
	zc_diag_init(&diag, "test_m68k_enc", diagnostic_stream);
	memset(&ctx, 0, sizeof(ctx));
	ctx.diag = &diag;
	count = (unsigned)diag.error_count;
	CHECK_I64(test_ops.directive(&ctx, "even", NULL), 0);
	CHECK_I64(test_ops.directive(&ctx, "text", NULL), 0);
	CHECK_I64(test_ops.directive(&ctx, "", NULL), 0);
	CHECK_U64(diag.error_count, count);
	CHECK_I64(test_ops.target == &test_target, 1);
}

/* Checks instructions that follow one another in one section: a branch resolved against labels before and after. */
static void
test_enc_sequence(void)
{
	/* The register-to-memory move and a branch after it in one section: the branch target is resolved after the move. */
	check_expected_text("move.l %d0,-(%sp)\nlabel: nop\nbra.s label", (const unsigned char *)"\x2F\x00\x4E\x71\x60\xFC", 6);
	check_expected_text("a: nop\nb: nop\nbsr.w a\nbsr.w b", (const unsigned char *)"\x4E\x71\x4E\x71\x61\x00\xFF\xFA\x61\x00\xFF\xF8", 12);
}

/* Checks that every instruction of the encoder has a worked vector. */
static void
test_enc_coverage(void)
{
	static const char *const mnemonics[] = {
		"move", "moveq", "movea", "lea", "pea", "clr", "add", "adda", "addi", "addq", "addx", "sub", "suba", "subi", "subq", "subx", "and",
		"andi", "or", "ori", "eor", "eori", "not", "neg", "negx", "muls", "mulu", "divs", "divu", "divsl", "divul", "lsl", "lsr", "asl",
		"asr", "ext", "extb", "swap", "cmp", "cmpa", "cmpi", "tst", "bra", "bsr", "beq", "bne", "jsr", "jmp", "rts", "link", "unlk",
		"movem", "trap", "illegal", "nop", "seq", "sne", "st", "sf"
	};
	unsigned index;

	/* Every mnemonic is the first word of some vector. */
	for (index = 0;
	     index < ZC_COUNTOF(mnemonics);
	     index++)
		check_mnemonic_has_vector(mnemonics[index]);
}


/*
 * One operand text of the parser tests with the operand it must give.
 */
struct parsed_case {
	const char *text;
	enum m68k_operand_kind kind;
	unsigned number;		/* the register, or the base register */
	unsigned index_reg;
	unsigned index_size;
	unsigned scale;
	int64_t value;			/* the constant of the expression */
	int symbolic;			/* the expression holds a symbol */
	uint32_t reglist;
};

/*
 * Checks that an operand text parses to the operand of a case.
 */
static void
check_parsed(
	const struct parsed_case *expected)
{
	int status;

	/* The statement assembles and has one operand. */
	status = parse_operands(expected->text);
	check_count++;
	if (status != 0 || capture_status != 0 || captured_count != 1) {
		sprintf(check_message, "[%.200s] was not parsed as one operand", expected->text);
		check_fail(__FILE__, __LINE__, check_message);
		return;
	}

	/* Every field of the operand is the one the syntax gives. */
	sprintf(check_message, "[%.150s] kind", expected->text);
	check_count++;
	if ((int)captured[0].kind != (int)expected->kind) {
		check_fail(__FILE__, __LINE__, check_message);
		return;
	}
	sprintf(check_message, "[%.150s] number", expected->text);
	check_count++;
	if (captured[0].number != expected->number)
		check_fail(__FILE__, __LINE__, check_message);
	sprintf(check_message, "[%.150s] index register", expected->text);
	check_count++;
	if (captured[0].index_reg != expected->index_reg)
		check_fail(__FILE__, __LINE__, check_message);
	sprintf(check_message, "[%.150s] index size", expected->text);
	check_count++;
	if (captured[0].index_size != expected->index_size)
		check_fail(__FILE__, __LINE__, check_message);
	sprintf(check_message, "[%.150s] scale", expected->text);
	check_count++;
	if (captured[0].scale != expected->scale)
		check_fail(__FILE__, __LINE__, check_message);
	sprintf(check_message, "[%.150s] register list", expected->text);
	check_count++;
	if (captured[0].reglist != expected->reglist)
		check_fail(__FILE__, __LINE__, check_message);
	sprintf(check_message, "[%.150s] expression value", expected->text);
	check_count++;
	if (captured[0].expr.value != expected->value)
		check_fail(__FILE__, __LINE__, check_message);
	sprintf(check_message, "[%.150s] expression symbol", expected->text);
	check_count++;
	if ((captured[0].expr.symbol != 0) != expected->symbolic)
		check_fail(__FILE__, __LINE__, check_message);

	/* An operand with an expression says whether the expression is a constant. */
	if (expected->kind != M68K_OPD_DREG && expected->kind != M68K_OPD_AREG && expected->kind != M68K_OPD_FREG &&
	    expected->kind != M68K_OPD_FPCR && expected->kind != M68K_OPD_DPAIR && expected->kind != M68K_OPD_REGLIST &&
	    expected->kind != M68K_OPD_IND && expected->kind != M68K_OPD_POSTINC && expected->kind != M68K_OPD_PREDEC) {
		sprintf(check_message, "[%.150s] expression is_constant", expected->text);
		check_count++;
		if ((captured[0].expr.is_constant != 0) == expected->symbolic)
			check_fail(__FILE__, __LINE__, check_message);
	}
}

/* Checks the parsed form of every operand syntax. */
static void
test_enc_operands(void)
{
	static const struct parsed_case cases[] = {
		{ "%d3", M68K_OPD_DREG, 3, 0, 0, 0, 0, 0, 0 },
		{ "d7", M68K_OPD_DREG, 7, 0, 0, 0, 0, 0, 0 },
		{ "%D0", M68K_OPD_DREG, 0, 0, 0, 0, 0, 0, 0 },
		{ "%a5", M68K_OPD_AREG, 5, 0, 0, 0, 0, 0, 0 },
		{ "A1", M68K_OPD_AREG, 1, 0, 0, 0, 0, 0, 0 },
		{ "%sp", M68K_OPD_AREG, 7, 0, 0, 0, 0, 0, 0 },
		{ "%SP", M68K_OPD_AREG, 7, 0, 0, 0, 0, 0, 0 },
		{ "%fp", M68K_OPD_AREG, 6, 0, 0, 0, 0, 0, 0 },
		{ "%fp0", M68K_OPD_FREG, 0, 0, 0, 0, 0, 0, 0 },
		{ "%fp7", M68K_OPD_FREG, 7, 0, 0, 0, 0, 0, 0 },
		{ "fp3", M68K_OPD_FREG, 3, 0, 0, 0, 0, 0, 0 },
		{ "%FP5", M68K_OPD_FREG, 5, 0, 0, 0, 0, 0, 0 },
		{ "%fpcr", M68K_OPD_FPCR, 0, 0, 0, 0, 0, 0, 0 },
		{ "%d1:%d2", M68K_OPD_DPAIR, 1, 2, 0, 0, 0, 0, 0 },
		{ "d7:d0", M68K_OPD_DPAIR, 7, 0, 0, 0, 0, 0, 0 },
		{ "%d0-%d3/%a2", M68K_OPD_REGLIST, 0, 0, 0, 0, 0, 0, 0x040F },
		{ "%a6-%sp", M68K_OPD_REGLIST, 0, 0, 0, 0, 0, 0, 0xC000 },
		{ "%fp0-%fp1", M68K_OPD_REGLIST, 0, 0, 0, 0, 0, 0, 0x30000 },
		{ "%d7-%d7", M68K_OPD_REGLIST, 0, 0, 0, 0, 0, 0, 0x80 },
		{ "%d0/%d2/%a0/%fp7", M68K_OPD_REGLIST, 0, 0, 0, 0, 0, 0, 0x800105 },
		{ "%a0/%d7", M68K_OPD_REGLIST, 0, 0, 0, 0, 0, 0, 0x180 },
		{ "#5", M68K_OPD_IMM, 0, 0, 0, 0, 5, 0, 0 },
		{ "#-7", M68K_OPD_IMM, 0, 0, 0, 0, -7, 0, 0 },
		{ "#sym", M68K_OPD_IMM, 0, 0, 0, 0, 0, 1, 0 },
		{ "#sym+3", M68K_OPD_IMM, 0, 0, 0, 0, 3, 1, 0 },
		{ "(%a2)", M68K_OPD_IND, 2, 0, 0, 0, 0, 0, 0 },
		{ "(%sp)", M68K_OPD_IND, 7, 0, 0, 0, 0, 0, 0 },
		{ "(a3)", M68K_OPD_IND, 3, 0, 0, 0, 0, 0, 0 },
		{ "( %a1 )", M68K_OPD_IND, 1, 0, 0, 0, 0, 0, 0 },
		{ "(%a2)+", M68K_OPD_POSTINC, 2, 0, 0, 0, 0, 0, 0 },
		{ "-(%sp)", M68K_OPD_PREDEC, 7, 0, 0, 0, 0, 0, 0 },
		{ "-(a4)", M68K_OPD_PREDEC, 4, 0, 0, 0, 0, 0, 0 },
		{ "8(%a6)", M68K_OPD_DISP, 6, 0, 0, 0, 8, 0, 0 },
		{ "(8,%a6)", M68K_OPD_DISP, 6, 0, 0, 0, 8, 0, 0 },
		{ "-4(%a6)", M68K_OPD_DISP, 6, 0, 0, 0, -4, 0, 0 },
		{ "(-4,%a6)", M68K_OPD_DISP, 6, 0, 0, 0, -4, 0, 0 },
		{ "sym(%a1)", M68K_OPD_DISP, 1, 0, 0, 0, 0, 1, 0 },
		{ "(sym+2,%a1)", M68K_OPD_DISP, 1, 0, 0, 0, 2, 1, 0 },
		{ "(%a0,%d1.l*4)", M68K_OPD_INDEX, 0, 1, 4, 4, 0, 0, 0 },
		{ "4(%a3,%a2.w)", M68K_OPD_INDEX, 3, 10, 2, 1, 4, 0, 0 },
		{ "(-8,%a1,%d7.w*8)", M68K_OPD_INDEX, 1, 7, 2, 8, -8, 0, 0 },
		{ "(%sp,%sp.l*2)", M68K_OPD_INDEX, 7, 15, 4, 2, 0, 0, 0 },
		{ "(4,%a3,%d2.L*2)", M68K_OPD_INDEX, 3, 2, 4, 2, 4, 0, 0 },
		{ "(sym,%a0,%d0.w)", M68K_OPD_INDEX, 0, 0, 2, 1, 0, 1, 0 },
		{ "(%pc)", M68K_OPD_PC_DISP, 0, 0, 0, 0, 0, 0, 0 },
		{ "8(%pc)", M68K_OPD_PC_DISP, 0, 0, 0, 0, 8, 0, 0 },
		{ "(8,%pc)", M68K_OPD_PC_DISP, 0, 0, 0, 0, 8, 0, 0 },
		{ "sym(%pc)", M68K_OPD_PC_DISP, 0, 0, 0, 0, 0, 1, 0 },
		{ "(8,%pc,%d1.w*2)", M68K_OPD_PC_INDEX, 0, 1, 2, 2, 8, 0, 0 },
		{ "(%pc,%a0.l)", M68K_OPD_PC_INDEX, 0, 8, 4, 1, 0, 0, 0 },
		{ "100", M68K_OPD_ABS_L, 0, 0, 0, 0, 100, 0, 0 },
		{ "100:l", M68K_OPD_ABS_L, 0, 0, 0, 0, 100, 0, 0 },
		{ "100:w", M68K_OPD_ABS_W, 0, 0, 0, 0, 100, 0, 0 },
		{ "-2:W", M68K_OPD_ABS_W, 0, 0, 0, 0, -2, 0, 0 },
		{ "sym", M68K_OPD_ABS_L, 0, 0, 0, 0, 0, 1, 0 },
		{ "sym+4", M68K_OPD_ABS_L, 0, 0, 0, 0, 4, 1, 0 },
		{ "sym:w", M68K_OPD_ABS_W, 0, 0, 0, 0, 0, 1, 0 },
		{ "(1+2)", M68K_OPD_ABS_L, 0, 0, 0, 0, 3, 0, 0 },
		{ "(sym)", M68K_OPD_ABS_L, 0, 0, 0, 0, 0, 1, 0 },
		{ "(sym+8)", M68K_OPD_ABS_L, 0, 0, 0, 0, 8, 1, 0 }
	};
	static const char *const refused[] = {
		"%d8", "%a8", "%fp8", "%foo", "%", "(%d0)", "(%fp0)", "(%a0,%d1)", "(%a0,%d1*2)", "(%a0,%d1.l*3)", "(%a0,%d1.b)",
		"(%a0,%d1.l*)", "(%a0,%fp0.l)", "(%a0,%pc.l)", "(%a0", "4(%a0", "(4,%a0", "(4,%d0)", "4(%d0)", "-(%d0)", "-(%pc)", "-(%a0",
		"%d0:%a1", "%d0:", "%d0:5", "%d0-", "%d0-%a1", "%a0-%d1", "%d3-%d1", "%d0/", "%d0/5", "%fp0-%d1", "%pc", "%d0-%pc", "100:x", "100:",
		"#", "#%d0", "(", ")", "(,%a0)", "()"
	};
	unsigned index;
	int status;

	/* Each text gives its operand. */
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++)
		check_parsed(&cases[index]);

	/* Two operands, with the comma between. */
	status = parse_operands("%d0, (%a1)+");
	CHECK_I64(status, 0);
	CHECK_U64(captured_count, 2);
	CHECK_U64(captured[0].kind, M68K_OPD_DREG);
	CHECK_U64(captured[1].kind, M68K_OPD_POSTINC);
	CHECK_U64(captured[1].number, 1);
	status = parse_operands("");
	CHECK_I64(status, 0);
	CHECK_U64(captured_count, 0);

	/* A text that is no operand is refused by the parser itself, which says so. */
	for (index = 0;
	     index < ZC_COUNTOF(refused);
	     index++) {
		status = parse_operands(refused[index]);
		check_count++;
		if (status == 0 || capture_status != -1) {
			sprintf(check_message, "[%.150s] was accepted by the operand parser", refused[index]);
			check_fail(__FILE__, __LINE__, check_message);
		}
	}
}

/*
 * Checks that an instruction with valid operands is encoded and that each kind of damage is refused: an operand
 * count it does not take, a size it does not take, a floating point register, nothing or register number 8 in
 * any place.  min_count and max_count are the operand counts the instruction takes.
 */
static void
check_form(
	const char *mnemonic,
	enum m68k_size size,
	enum m68k_size bad_size,
	unsigned count,
	struct m68k_asm_operand first,
	struct m68k_asm_operand second,
	unsigned min_count,
	unsigned max_count)
{
	struct m68k_asm_inst inst;
	struct m68k_asm_inst damaged;
	struct m68k_encoded encoded;
	const char *message;
	unsigned place;
	unsigned other;
	int status;

	/* The instruction itself is encoded. */
	make_inst(&inst, mnemonic, size, count, first, second);
	status = m68k_encode(&inst, &encoded, &message);
	check_count++;
	if (status != 0) {
		sprintf(check_message, "[%s] valid operands were refused: %s", mnemonic, message);
		check_fail(__FILE__, __LINE__, check_message);
		return;
	}

	/* Every operand count it does not take is refused. */
	for (other = 0;
	     other <= 2;
	     other++) {
		if (other >= min_count && other <= max_count)
			continue;
		damaged = inst;
		damaged.operand_count = other;
		check_error(&damaged, "wrong number of operands");
	}

	/* A size it does not take is refused. */
	damaged = inst;
	damaged.size = bad_size;
	status = m68k_encode(&damaged, &encoded, &message);
	check_count++;
	if (status == 0) {
		sprintf(check_message, "[%s] was accepted with a size it does not take", mnemonic);
		check_fail(__FILE__, __LINE__, check_message);
	}

	/* Each place in turn: a floating point register, nothing, and register number 8. */
	for (place = 0;
	     place < count;
	     place++) {
		damaged = inst;
		damaged.op[place] = op_kind(M68K_OPD_FREG, 0, 0);
		status = m68k_encode(&damaged, &encoded, &message);
		check_count++;
		if (status == 0) {
			sprintf(check_message, "[%s] was accepted with a floating point register in place %u", mnemonic, place);
			check_fail(__FILE__, __LINE__, check_message);
		}
		damaged = inst;
		damaged.op[place] = op_none();
		status = m68k_encode(&damaged, &encoded, &message);
		check_count++;
		if (status == 0) {
			sprintf(check_message, "[%s] was accepted with no operand in place %u", mnemonic, place);
			check_fail(__FILE__, __LINE__, check_message);
		}
		if (inst.op[place].kind == M68K_OPD_DREG || inst.op[place].kind == M68K_OPD_AREG ||
		    inst.op[place].kind == M68K_OPD_IND || inst.op[place].kind == M68K_OPD_DPAIR) {
			damaged = inst;
			damaged.op[place].number = 8;
			status = m68k_encode(&damaged, &encoded, &message);
			check_count++;
			if (status == 0) {
				sprintf(check_message, "[%s] was accepted with register number 8 in place %u", mnemonic, place);
				check_fail(__FILE__, __LINE__, check_message);
			}
		}
		if (inst.op[place].kind == M68K_OPD_DPAIR) {
			damaged = inst;
			damaged.op[place].index_reg = 8;
			status = m68k_encode(&damaged, &encoded, &message);
			check_count++;
			if (status == 0) {
				sprintf(check_message, "[%s] was accepted with the second register 8 in place %u", mnemonic, place);
				check_fail(__FILE__, __LINE__, check_message);
			}
		}
	}
}

/* Checks the damage to every instruction with valid operands. */
static void
test_enc_forms(void)
{
	static const char *const sized[] = {
		"move", "add", "sub", "and", "or", "eor", "cmp", "addx", "subx"
	};
	static const char *const unary[] = {
		"clr", "neg", "negx", "not", "tst"
	};
	static const char *const immediate[] = {
		"addi", "subi", "andi", "ori", "eori", "cmpi", "addq", "subq"
	};
	static const char *const address[] = {
		"adda", "suba", "cmpa"
	};
	static const char *const word_muldiv[] = {
		"muls", "mulu", "divs", "divu"
	};
	static const char *const shifts[] = {
		"asl", "asr", "lsl", "lsr"
	};
	static const char *const branches[] = {
		"bra", "bsr", "bhi", "bls", "bcc", "bcs", "bne", "beq", "bvc", "bvs", "bpl", "bmi", "bge", "blt", "bgt", "ble"
	};
	static const char *const sets[] = {
		"st", "sf", "shi", "sls", "scc", "scs", "sne", "seq", "svc", "svs", "spl", "smi", "sge", "slt", "sgt", "sle"
	};
	unsigned index;

	/* The instructions with a data register source and destination. */
	for (index = 0;
	     index < ZC_COUNTOF(sized);
	     index++)
		check_form(sized[index], M68K_SIZE_L, M68K_SIZE_X, 2, op_dreg(0), op_dreg(1), 2, 2);
	for (index = 0;
	     index < ZC_COUNTOF(unary);
	     index++)
		check_form(unary[index], M68K_SIZE_L, M68K_SIZE_X, 1, op_dreg(0), op_none(), 1, 1);
	for (index = 0;
	     index < ZC_COUNTOF(immediate);
	     index++)
		check_form(immediate[index], M68K_SIZE_L, M68K_SIZE_X, 2, op_imm(1), op_dreg(0), 2, 2);
	for (index = 0;
	     index < ZC_COUNTOF(address);
	     index++)
		check_form(address[index], M68K_SIZE_L, M68K_SIZE_B, 2, op_dreg(0), op_areg(1), 2, 2);
	for (index = 0;
	     index < ZC_COUNTOF(word_muldiv);
	     index++) {
		check_form(word_muldiv[index], M68K_SIZE_W, M68K_SIZE_B, 2, op_dreg(0), op_dreg(1), 2, 2);
		check_form(word_muldiv[index], M68K_SIZE_L, M68K_SIZE_B, 2, op_dreg(0), op_dreg(1), 2, 2);
	}
	for (index = 0;
	     index < ZC_COUNTOF(shifts);
	     index++) {
		check_form(shifts[index], M68K_SIZE_L, M68K_SIZE_X, 2, op_imm(1), op_dreg(0), 1, 2);
		check_form(shifts[index], M68K_SIZE_W, M68K_SIZE_L, 1, op_kind(M68K_OPD_IND, 0, 0), op_none(), 1, 2);
		check_form(shifts[index], M68K_SIZE_B, M68K_SIZE_X, 2, op_dreg(2), op_dreg(0), 1, 2);
	}
	for (index = 0;
	     index < ZC_COUNTOF(branches);
	     index++)
		check_form(branches[index], M68K_SIZE_W, M68K_SIZE_X, 1, op_symbol(M68K_OPD_TARGET, 0, 1, 0), op_none(), 1, 1);
	for (index = 0;
	     index < ZC_COUNTOF(sets);
	     index++)
		check_form(sets[index], M68K_SIZE_NONE, M68K_SIZE_L, 1, op_dreg(0), op_none(), 1, 1);

	/* The instructions with their own shapes. */
	check_form("movea", M68K_SIZE_L, M68K_SIZE_B, 2, op_dreg(0), op_areg(1), 2, 2);
	check_form("moveq", M68K_SIZE_NONE, M68K_SIZE_W, 2, op_imm(1), op_dreg(0), 2, 2);
	check_form("lea", M68K_SIZE_NONE, M68K_SIZE_W, 2, op_kind(M68K_OPD_IND, 0, 0), op_areg(1), 2, 2);
	check_form("pea", M68K_SIZE_NONE, M68K_SIZE_W, 1, op_kind(M68K_OPD_IND, 0, 0), op_none(), 1, 1);
	check_form("divsl", M68K_SIZE_L, M68K_SIZE_W, 2, op_dreg(0), op_pair(1, 2), 2, 2);
	check_form("divul", M68K_SIZE_L, M68K_SIZE_W, 2, op_dreg(0), op_pair(1, 2), 2, 2);
	check_form("muls", M68K_SIZE_L, M68K_SIZE_B, 2, op_dreg(0), op_pair(1, 2), 2, 2);
	check_form("divu", M68K_SIZE_L, M68K_SIZE_B, 2, op_dreg(0), op_pair(1, 2), 2, 2);
	check_form("ext", M68K_SIZE_W, M68K_SIZE_B, 1, op_dreg(0), op_none(), 1, 1);
	check_form("ext", M68K_SIZE_L, M68K_SIZE_X, 1, op_dreg(0), op_none(), 1, 1);
	check_form("extb", M68K_SIZE_L, M68K_SIZE_W, 1, op_dreg(0), op_none(), 1, 1);
	check_form("swap", M68K_SIZE_NONE, M68K_SIZE_L, 1, op_dreg(0), op_none(), 1, 1);
	check_form("jsr", M68K_SIZE_NONE, M68K_SIZE_W, 1, op_kind(M68K_OPD_IND, 0, 0), op_none(), 1, 1);
	check_form("jmp", M68K_SIZE_NONE, M68K_SIZE_W, 1, op_kind(M68K_OPD_IND, 0, 0), op_none(), 1, 1);
	check_form("link", M68K_SIZE_W, M68K_SIZE_B, 2, op_areg(6), op_imm(0), 2, 2);
	check_form("link", M68K_SIZE_L, M68K_SIZE_X, 2, op_areg(6), op_imm(0), 2, 2);
	check_form("unlk", M68K_SIZE_NONE, M68K_SIZE_W, 1, op_areg(6), op_none(), 1, 1);
	check_form("movem", M68K_SIZE_L, M68K_SIZE_B, 2, op_list(1), op_kind(M68K_OPD_IND, 0, 0), 2, 2);
	check_form("movem", M68K_SIZE_W, M68K_SIZE_X, 2, op_kind(M68K_OPD_POSTINC, 0, 0), op_list(1), 2, 2);
	check_form("trap", M68K_SIZE_NONE, M68K_SIZE_W, 1, op_imm(0), op_none(), 1, 1);
	check_form("nop", M68K_SIZE_NONE, M68K_SIZE_W, 0, op_none(), op_none(), 0, 0);
	check_form("rts", M68K_SIZE_NONE, M68K_SIZE_W, 0, op_none(), op_none(), 0, 0);
	check_form("illegal", M68K_SIZE_NONE, M68K_SIZE_W, 0, op_none(), op_none(), 0, 0);

	/* An address register operand that is valid where it is written, with a garbage number where none is read. */
	{
		struct m68k_asm_inst inst;
		struct m68k_encoded encoded;
		const char *message;
		int status;

		/* The number field of an absolute address, a PC-relative operand and an immediate value is not read. */
		make_inst(&inst, "move", M68K_SIZE_L, 2, op_kind(M68K_OPD_ABS_L, 99, 4), op_kind(M68K_OPD_ABS_W, 99, 4));
		status = m68k_encode(&inst, &encoded, &message);
		CHECK_I64(status, 0);
		make_inst(&inst, "move", M68K_SIZE_L, 2, op_kind(M68K_OPD_PC_DISP, 99, 4), op_dreg(0));
		status = m68k_encode(&inst, &encoded, &message);
		CHECK_I64(status, 0);
		make_inst(&inst, "move", M68K_SIZE_L, 2, op_kind(M68K_OPD_IMM, 99, 4), op_dreg(0));
		status = m68k_encode(&inst, &encoded, &message);
		CHECK_I64(status, 0);
		make_inst(&inst, "move", M68K_SIZE_L, 2, op_index(M68K_OPD_PC_INDEX, 99, 4, 1, 2, 1), op_dreg(0));
		status = m68k_encode(&inst, &encoded, &message);
		CHECK_I64(status, 0);
	}
}

/* Checks that text the encoder cannot take is refused with an error. */
static void
test_enc_errors(void)
{
	unsigned index;

	/* Every text of the list is refused and reported. */
	for (index = 0;
	     index < ZC_COUNTOF(rejected_texts);
	     index++)
		check_rejected(rejected_texts[index]);

	/* An unknown directive is the core's error, and the instructions around a refused one are still assembled. */
	check_rejected(".frobnicate");
	check_rejected("move.l %d0,#4\nnop");
}

int
main(void)
{
	int status;

	/* Prepares the target and the operation table the tests assemble with. */
	make_test_ops();

	/* Runs the groups of checks. */
	test_enc_vectors();
	test_enc_sweeps();
	test_enc_parse();
	test_enc_operands();
	test_enc_forms();
	test_enc_relocs();
	test_enc_apply_fixup();
	test_enc_targets();
	test_enc_api();
	test_enc_format();
	test_enc_hooks();
	test_enc_sequence();
	test_enc_coverage();
	test_enc_errors();

	/* Reports the result. */
	status = check_report("test_m68k_enc");

	/* The exit status is the report's. */
	return status;
}
