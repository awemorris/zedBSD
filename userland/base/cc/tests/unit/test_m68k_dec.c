/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the independent m68k decoder.
 *
 * The decoder is written from the programmer's reference manual alone.  Its
 * tests are of five kinds.  The worked vectors give bytes worked out by hand
 * from the instruction formats of the manual (chapter 8, the effective
 * address fields of chapter 2 and the extension words of 2.1 and 2.5) and the
 * text they must decode to.  The short forms are encodings that mean the same
 * as a more common one.  The refusal tests give byte strings outside the
 * subset, every proper prefix of every worked vector (which must be refused
 * without reading past the end), and a text buffer that is too small.  The
 * sweep decodes every first word of the operation code map with several
 * tails, and the random test decodes a million byte strings under the
 * sanitizers, both checking what any decode must satisfy.
 *
 * The round trip with the encoder is a later test.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "tests/m68kdec.h"

/* The most bytes of one instruction (and of one vector) the tests build. */
#define INSTRUCTION_SIZE	40

/* The most characters of the text of one instruction. */
#define TEXT_SIZE		256

/* How many random byte strings the random test decodes. */
#define RANDOM_CASES		1000000UL

/* How many worked vectors the table test needs at least. */
#define TABLE_MINIMUM		300UL

/* How many short-form vectors the short-form test needs at least. */
#define SHORT_MINIMUM		30UL

/* How many refusals the refusal test needs at least. */
#define REJECT_MINIMUM		40UL

/*
 * One worked vector: bytes, and the text of the instruction they decode to, with how the manual gives them.
 */
struct dec_vector {
	const char *bytes;		/* hex bytes separated by spaces */
	const char *text;		/* the decoded instruction; NULL when the bytes must be refused */
	const char *derivation;		/* how the bytes follow from the manual */
};

/* Forward declarations of the static functions. */
static unsigned hex_bytes(const char *text, unsigned char *out);
static unsigned char *exact_copy(const unsigned char *bytes, unsigned count);
static void check_vector(const struct dec_vector *vector);
static void check_invariants(const unsigned char *bytes, size_t length);
static void test_dec_table(void);
static void test_dec_conditions(void);
static void test_dec_short_forms(void);
static void test_dec_truncated(void);
static void test_dec_text_size(void);
static void test_dec_reject(void);
static void test_dec_sweep(void);
static void test_dec_random_bytes(void);

/*
 * The instructions of the integer and floating-point sets, with the bytes worked out by hand.
 *
 * A first word is written as its fields: for move, 00 SS DDD MMM mmm rrr (the destination register, then its mode, then the source mode and register); for the arithmetic group, the group number, the register, the opmode and the effective address.  An effective address is written mode:register, so 010:000 is (%a0).  An extension word of an index mode is D/A, register, W/L, scale, 0, disp8.
 *
 * Values referenced: [M68KPRM] 8 (the operation code map and the instruction formats), 2.1 Figure 2-2 and Table 2-1 (the extension words), 2.2 (the effective address fields), and the instruction pages of 4 and 5.
 */
static const struct dec_vector table_vectors[] = {
	/* MOVE between registers, 00 SS: 01 byte, 11 word, 10 long. */
	{ "20 01", "move.l\t%d1, %d0", "0010 000 000 000 001: long, destination d0, source d1" },
	{ "34 03", "move.w\t%d3, %d2", "0011 010 000 000 011: word, destination d2, source d3" },
	{ "10 01", "move.b\t%d1, %d0", "0001 000 000 000 001: byte" },
	{ "2E 07", "move.l\t%d7, %d7", "0010 111 000 000 111: register 7 of both" },
	{ "24 4F", "movea.l\t%sp, %a2", "0010 010 001 001 111: destination mode 001 is an address register, so movea; source a7 is written %sp" },
	{ "30 40", "movea.w\t%d0, %a0", "0011 000 001 000 000: movea.w d0 to a0" },
	{ "20 49", "movea.l\t%a1, %a0", "0010 000 001 001 001: source mode 001 register 1" },
	{ "24 12", "move.l\t(%a2), %d2", "0010 010 000 010 010: source mode 010 register 2" },
	{ "12 18", "move.b\t(%a0)+, %d1", "0001 001 000 011 000: source mode 011 is post-increment" },
	{ "2F 0C", "move.l\t%a4, -(%sp)", "0010 111 100 001 100: destination register 7 mode 100 (pre-decrement), source a4" },
	{ "22 D8", "move.l\t(%a0)+, (%a1)+", "0010 001 011 011 000: destination mode 011 register 1, source mode 011 register 0" },
	{ "23 20", "move.l\t-(%a0), -(%a1)", "0010 001 100 100 000: pre-decrement both" },

	/* MOVE with displacement, immediate, absolute and PC-relative operands. */
	{ "20 2F 00 14", "move.l\t20(%sp), %d0", "source mode 101 register 7: d16 is the word 0014" },
	{ "23 40 00 08", "move.l\t%d0, 8(%a1)", "destination register 1 mode 101: the displacement word follows" },
	{ "25 69 00 04 00 08", "move.l\t4(%a1), 8(%a2)", "0010 010 101 101 001: the source displacement word comes before the destination one" },
	{ "20 2F FF FC", "move.l\t-4(%sp), %d0", "d16 FFFC is -4" },
	{ "20 28 00 00", "move.l\t0(%a0), %d0", "mode 101 with displacement 0 is written 0(%a0), not (%a0)" },
	{ "10 3C 00 FF", "move.b\t#-1, %d0", "source 111:100 is an immediate; a byte is the low byte of a word, FF is -1" },
	{ "10 3C 00 7F", "move.b\t#127, %d0", "byte immediate 7F" },
	{ "10 3C 00 80", "move.b\t#-128, %d0", "byte immediate 80 is -128" },
	{ "30 3C FF FF", "move.w\t#-1, %d0", "word immediate FFFF is -1" },
	{ "30 3C 80 00", "move.w\t#-32768, %d0", "word immediate 8000" },
	{ "20 3C 00 00 00 01", "move.l\t#1, %d0", "long immediate: two words, the more significant first" },
	{ "20 3C 80 00 00 00", "move.l\t#-2147483648, %d0", "long immediate 80000000" },
	{ "20 3C 7F FF FF FF", "move.l\t#2147483647, %d0", "long immediate 7FFFFFFF" },
	{ "20 3C FF FF FF FF", "move.l\t#-1, %d0", "long immediate FFFFFFFF" },
	{ "21 C0 10 00", "move.l\t%d0, 4096:w", "destination register 000 mode 111 (the fields 000 111 give 0x1C0): absolute short, address word 1000" },
	{ "21 C0 FF FC", "move.l\t%d0, -4:w", "absolute short FFFC is sign-extended to -4" },
	{ "23 C0 00 01 00 00", "move.l\t%d0, 65536", "destination register 001 mode 111: absolute long 00010000" },
	{ "20 39 12 34 56 78", "move.l\t305419896, %d0", "source 111:001 is absolute long, 12345678 is 305419896" },
	{ "20 38 00 10", "move.l\t16:w, %d0", "source 111:000 is absolute short" },
	{ "20 3A 00 08", "move.l\t8(%pc), %d0", "source 111:010 is d16(PC): the word is written as it is" },
	{ "20 3A FF F0", "move.l\t-16(%pc), %d0", "d16(PC) FFF0 is -16" },

	/* CAS: 0000 1SS0 11 mode register, then 0000 000u uu00 0ccc; the text is Dc, Du, ea.  SS is 01 byte, 10 word, 11 long. */
	{ "0A D0 00 40", "cas.b\t%d0, %d1, (%a0)", "0000 1 01 0 11 010 000: byte, (a0); register word Du=1 in bits 8-6 (0040), Dc=0" },
	{ "0C E9 00 C2 00 08", "cas.w\t%d2, %d3, 8(%a1)", "0000 1 10 0 11 101 001: word, d16(a1); register word Du=3 (00C0) | Dc=2 is 00C2; the displacement word 0008 follows it" },
	{ "0E F2 01 C4 3C 00", "cas.l\t%d4, %d7, (0,%a2,%d3.l*4)", "0000 1 11 0 11 110 010: long, (d8,a2,Xn); register word Du=7 (01C0) | Dc=4 is 01C4; index word 0 011 1 10 0 00000000 is 3C00" },
	{ "0E F8 00 00 10 00", "cas.l\t%d0, %d0, 4096:w", "0000 1 11 0 11 111 000: absolute short, address word 1000 after the register word" },
	{ "0C F9 01 46 00 01 00 00", "cas.w\t%d6, %d5, 65536", "0000 1 10 0 11 111 001: absolute long; register word Du=5 (0140) | Dc=6 is 0146" },
	{ "0A E7 01 C7", "cas.b\t%d7, %d7, -(%sp)", "0000 1 01 0 11 100 111: pre-decrement of a7; both registers 7 (01C0 | 7)" },
	{ "0E D9 00 01", "cas.l\t%d1, %d0, (%a1)+", "0000 1 11 0 11 011 001: post-increment of a1; Du=0, Dc=1" },

	/* MOVE with the index modes: the brief extension word D/A reg W/L scale 0 disp8. */
	{ "20 30 1C 08", "move.l\t(8,%a0,%d1.l*4), %d0", "ext 0 001 1 10 0 00001000: index d1 long, scale field 10 is 4, disp 8" },
	{ "20 30 90 00", "move.l\t(0,%a0,%a1.w*1), %d0", "ext 1 001 0 00 0 00000000: index register is a1, word, scale 1" },
	{ "20 30 10 FE", "move.l\t(-2,%a0,%d1.w*1), %d0", "disp8 FE is -2" },
	{ "20 30 18 7F", "move.l\t(127,%a0,%d1.l*1), %d0", "disp8 7F is 127" },
	{ "20 30 F8 80", "move.l\t(-128,%a0,%sp.l*1), %d0", "ext 1 111 1 00 0 10000000: index a7 is written %sp, disp8 80 is -128" },
	{ "20 30 06 00", "move.l\t(0,%a0,%d0.w*8), %d0", "scale field 11 is 8" },
	{ "20 30 02 00", "move.l\t(0,%a0,%d0.w*2), %d0", "scale field 01 is 2" },
	{ "22 3B 08 04", "move.l\t(4,%pc,%d0.l*1), %d1", "source 111:011 is (d8,PC,Xn): ext 0 000 1 00 0 00000100" },
	{ "20 37 00 00", "move.l\t(0,%sp,%d0.w*1), %d0", "mode 110 register 7: the base is a7" },

	/* MOVE with the full extension word: 1 BS IS BD-size 0 I/IS after the index fields. */
	{ "20 30 1B 30 00 01 86 A0", "move.l\t(100000,%a0,%d1.l*2), %d0", "ext 0001 1011 0011 0000: index d1 long scale 2 (01), bit 8 set, BD size 11 long: 000186A0 is 100000" },
	{ "20 30 19 20 FF 00", "move.l\t(-256,%a0,%d1.l*1), %d0", "ext 0001 1001 0010 0000: BD size 10 word: FF00 is -256" },
	{ "20 30 19 10", "move.l\t(0,%a0,%d1.l*1), %d0", "ext 0001 1001 0001 0000: BD size 01 null, no displacement word" },
	{ "20 30 01 60 00 10", "move.l\t(16,%a0), %d0", "ext 0000 0001 0110 0000: index suppress (bit 6), BD word: 0010 is 16" },
	{ "20 30 01 70 00 00 80 00", "move.l\t(32768,%a0), %d0", "ext 0000 0001 0111 0000: index suppress, BD long: 00008000" },
	{ "20 3B 01 70 FF FF FF F0", "move.l\t(-16,%pc), %d0", "PC base, index suppressed, BD long FFFFFFF0" },
	{ "20 3B 19 30 00 00 10 00", "move.l\t(4096,%pc,%d1.l*1), %d0", "PC base, index d1 long, BD long 00001000" },

	/* MOVEQ: 0111 rrr 0 data. */
	{ "70 50", "moveq\t#80, %d0", "0111 000 0 0101 0000" },
	{ "7E FF", "moveq\t#-1, %d7", "0111 111 0 11111111: data FF is -1" },
	{ "76 7F", "moveq\t#127, %d3", "data 7F" },
	{ "72 80", "moveq\t#-128, %d1", "data 80 is -128" },
	{ "70 00", "moveq\t#0, %d0", "data 00" },

	/* LEA, PEA, JSR and JMP take the control modes. */
	{ "4F EF 00 0C", "lea\t12(%sp), %sp", "0100 111 111 101 111: lea, register a7, mode 101 register 7" },
	{ "43 D0", "lea\t(%a0), %a1", "0100 001 111 010 000: lea (a0),a1" },
	{ "41 F9 00 00 03 E8", "lea\t1000, %a0", "ea 111:001 absolute long 000003E8" },
	{ "41 FA 00 10", "lea\t16(%pc), %a0", "ea 111:010" },
	{ "49 F3 2C 04", "lea\t(4,%a3,%d2.l*4), %a4", "0100 100 111 110 011: ext 0 010 1 10 0 00000100" },
	{ "48 68 00 04", "pea\t4(%a0)", "0100 1000 01 101 000" },
	{ "48 51", "pea\t(%a1)", "0100 1000 01 010 001" },
	{ "48 79 00 00 10 00", "pea\t4096", "0100 1000 01 111 001: absolute long" },
	{ "4E B9 00 00 12 34", "jsr\t4660", "0100 1110 10 111 001: absolute long 1234" },
	{ "4E 90", "jsr\t(%a0)", "0100 1110 10 010 000" },
	{ "4E AA 00 08", "jsr\t8(%a2)", "0100 1110 10 101 010" },
	{ "4E BA 00 08", "jsr\t8(%pc)", "0100 1110 10 111 010" },
	{ "4E ED 00 08", "jmp\t8(%a5)", "0100 1110 11 101 101" },
	{ "4E D1", "jmp\t(%a1)", "0100 1110 11 010 001" },
	{ "4E F9 00 00 00 40", "jmp\t64", "0100 1110 11 111 001" },

	/* The instructions without operands, trap, link, unlk, swap and ext. */
	{ "4E 75", "rts", "0100 1110 0111 0101" },
	{ "4E 71", "nop", "0100 1110 0111 0001" },
	{ "4A FC", "illegal", "0100 1010 1111 1100" },
	{ "4E 40", "trap\t#0", "0100 1110 0100 vector 0" },
	{ "4E 4F", "trap\t#15", "vector 15" },
	{ "4E 56 FF F8", "link.w\t%a6, #-8", "0100 1110 0101 0 110: displacement word FFF8" },
	{ "4E 57 00 10", "link.w\t%sp, #16", "0100 1110 0101 0 111" },
	{ "48 0E FF FF FF 00", "link.l\t%a6, #-256", "0100 1000 0000 1 110: displacement long FFFFFF00" },
	{ "4E 5E", "unlk\t%a6", "0100 1110 0101 1 110" },
	{ "4E 5F", "unlk\t%sp", "0100 1110 0101 1 111" },
	{ "48 43", "swap\t%d3", "0100 1000 0100 0 011" },
	{ "48 80", "ext.w\t%d0", "0100 100 010 000 000: opmode 010 byte to word" },
	{ "48 C1", "ext.l\t%d1", "opmode 011 word to long" },
	{ "49 C2", "extb.l\t%d2", "opmode 111 byte to long" },

	/* CLR, NEG, NEGX, NOT and TST with a size field in bits 7-6. */
	{ "42 90", "clr.l\t(%a0)", "0100 0010 10 010 000" },
	{ "42 00", "clr.b\t%d0", "0100 0010 00 000 000" },
	{ "42 67", "clr.w\t-(%sp)", "0100 0010 01 100 111" },
	{ "44 80", "neg.l\t%d0", "0100 0100 10 000 000" },
	{ "40 81", "negx.l\t%d1", "0100 0000 10 000 001" },
	{ "46 02", "not.b\t%d2", "0100 0110 00 000 010" },
	{ "4A 80", "tst.l\t%d0", "0100 1010 10 000 000" },
	{ "4A 48", "tst.w\t%a0", "tst takes an address register for a word" },
	{ "4A 88", "tst.l\t%a0", "tst takes an address register for a long word" },
	{ "4A BC 00 00 00 01", "tst.l\t#1", "tst takes an immediate on the 68020 and later" },
	{ "4A 3C 00 01", "tst.b\t#1", "byte immediate" },
	{ "4A BA 00 08", "tst.l\t8(%pc)", "tst takes the program counter modes" },
	{ "4A 39 00 00 10 00", "tst.b\t4096", "0100 1010 00 111 001" },

	/* ADDQ and SUBQ: 0101 data 0|1 size ea. */
	{ "52 80", "addq.l\t#1, %d0", "0101 001 0 10 000 000" },
	{ "51 8F", "subq.l\t#8, %sp", "0101 000 1 10 001 111: data 000 means 8, subq is bit 8" },
	{ "56 50", "addq.w\t#3, (%a0)", "0101 011 0 01 010 000" },
	{ "52 00", "addq.b\t#1, %d0", "0101 001 0 00 000 000" },
	{ "5A 88", "addq.l\t#5, %a0", "0101 101 0 10 001 000: an address register destination" },
	{ "52 B8 00 10", "addq.l\t#1, 16:w", "0101 001 0 10 111 000" },
	{ "50 80", "addq.l\t#8, %d0", "data 000 is 8" },
	{ "5F 41", "subq.w\t#7, %d1", "0101 111 1 01 000 001" },

	/* Scc and DBcc: 0101 cond 11 ea, and 0101 cond 11001 reg. */
	{ "57 C0", "seq\t%d0", "0101 0111 11 000 000: condition 0111 is eq" },
	{ "56 D0", "sne\t(%a0)", "0101 0110 11 010 000" },
	{ "50 C0", "st\t%d0", "condition 0000 is t" },
	{ "51 C0", "sf\t%d0", "condition 0001 is f" },
	{ "5E E7", "sgt\t-(%sp)", "0101 1110 11 100 111" },
	{ "57 C8 00 04", "dbeq\t%d0, .+6", "0101 0111 11001 000: the displacement 0004 counts from the word after the first, so the target is 2 + 4" },
	{ "51 C8 FF FC", "dbf\t%d0, .-2", "0101 0001 11001 000: displacement FFFC is -4, the target 2 - 4" },
	{ "51 CF 00 00", "dbf\t%d7, .+2", "the count register field is a data register: register 7 is %d7, not %sp" },

	/* Branches: 0110 cond disp8, with a word or a long displacement after a 00 or FF byte. */
	{ "60 06", "bra.s\t.+8", "0110 0000 disp8 06: the target is 2 + 6" },
	{ "60 FE", "bra.s\t.+0", "disp8 FE is -2" },
	{ "60 00 00 10", "bra.w\t.+18", "disp8 00 means a word displacement 0010" },
	{ "60 00 FF F0", "bra.w\t.-14", "word displacement FFF0 is -16" },
	{ "60 00 00 00", "bra.w\t.+2", "word displacement 0" },
	{ "60 FF 00 00 01 00", "bra.l\t.+258", "disp8 FF means a long displacement 00000100" },
	{ "61 FF FF FF FF 00", "bsr.l\t.-254", "bsr is condition 0001; long displacement FFFFFF00 is -256" },
	{ "61 00 FF F0", "bsr.w\t.-14", "bsr.w" },
	{ "61 10", "bsr.s\t.+18", "bsr.s disp 10" },
	{ "66 12", "bne.s\t.+20", "0110 0110 disp 12" },
	{ "67 00 00 40", "beq.w\t.+66", "beq.w" },
	{ "6F FF 00 00 00 10", "ble.l\t.+18", "ble.l" },

	/* The word and long arithmetic: 1101 add, 1001 sub, 1100 and, 1000 or. */
	{ "D0 81", "add.l\t%d1, %d0", "1101 000 010 000 001: opmode 010 is long ea to Dn" },
	{ "D4 50", "add.w\t(%a0), %d2", "1101 010 001 010 000: opmode 001" },
	{ "D1 90", "add.l\t%d0, (%a0)", "1101 000 110 010 000: opmode 110 is Dn to ea" },
	{ "D0 01", "add.b\t%d1, %d0", "opmode 000" },
	{ "D0 88", "add.l\t%a0, %d0", "an address register is a long source" },
	{ "D0 48", "add.w\t%a0, %d0", "an address register is a word source" },
	{ "D0 BC 00 00 00 01", "add.l\t#1, %d0", "immediate source" },
	{ "D1 A8 00 04", "add.l\t%d0, 4(%a0)", "1101 000 110 101 000" },
	{ "DE 82", "add.l\t%d2, %d7", "1101 111 010 000 010" },
	{ "D1 81", "addx.l\t%d1, %d0", "1101 000 1 10 00 0 001: addx data registers, source Ry in bits 2-0, destination Rx in bits 11-9" },
	{ "D1 89", "addx.l\t-(%a1), -(%a0)", "R/M bit set: pre-decrement" },
	{ "D5 01", "addx.b\t%d1, %d2", "1101 010 1 00 00 0 001" },
	{ "D3 C0", "adda.l\t%d0, %a1", "1101 001 111 000 000: opmode 111 is adda.l" },
	{ "DE FC 00 04", "adda.w\t#4, %sp", "1101 111 011 111 100: opmode 011 is adda.w; immediate word" },
	{ "DF FC FF FF FF FC", "adda.l\t#-4, %sp", "opmode 111, immediate long" },
	{ "90 81", "sub.l\t%d1, %d0", "1001 000 010 000 001" },
	{ "91 A8 00 04", "sub.l\t%d0, 4(%a0)", "1001 000 110 101 000" },
	{ "91 C9", "suba.l\t%a1, %a0", "1001 000 111 001 001" },
	{ "91 81", "subx.l\t%d1, %d0", "1001 000 1 10 00 0 001" },
	{ "91 89", "subx.l\t-(%a1), -(%a0)", "R/M set" },
	{ "C0 81", "and.l\t%d1, %d0", "1100 000 010 000 001" },
	{ "C1 90", "and.l\t%d0, (%a0)", "1100 000 110 010 000" },
	{ "C0 BC 00 00 00 FF", "and.l\t#255, %d0", "immediate source" },
	{ "C0 C1", "mulu.w\t%d1, %d0", "1100 000 011 000 001" },
	{ "C5 D0", "muls.w\t(%a0), %d2", "1100 010 111 010 000" },
	{ "80 81", "or.l\t%d1, %d0", "1000 000 010 000 001" },
	{ "87 11", "or.b\t%d3, (%a1)", "1000 011 100 010 001" },
	{ "80 C1", "divu.w\t%d1, %d0", "1000 000 011 000 001" },
	{ "81 FC 00 0A", "divs.w\t#10, %d0", "1000 000 111 111 100: immediate word" },
	{ "B3 80", "eor.l\t%d1, %d0", "1011 001 110 000 000: eor is opmode 110" },
	{ "B1 10", "eor.b\t%d0, (%a0)", "1011 000 100 010 000" },
	{ "B0 81", "cmp.l\t%d1, %d0", "1011 000 010 000 001" },
	{ "B0 7C 00 05", "cmp.w\t#5, %d0", "immediate word" },
	{ "B0 88", "cmp.l\t%a0, %d0", "an address register is a long source" },
	{ "B1 C9", "cmpa.l\t%a1, %a0", "1011 000 111 001 001" },
	{ "B2 D0", "cmpa.w\t(%a0), %a1", "1011 001 011 010 000" },

	/* The immediate operations: 0000 op size ea, the immediate before the effective address's words. */
	{ "06 80 00 00 03 E8", "addi.l\t#1000, %d0", "0000 0110 10 000 000: immediate long 000003E8" },
	{ "04 50 00 05", "subi.w\t#5, (%a0)", "0000 0100 01 010 000" },
	{ "02 80 00 00 00 FF", "andi.l\t#255, %d0", "0000 0010 10 000 000" },
	{ "00 01 00 03", "ori.b\t#3, %d1", "0000 0000 00 000 001: byte immediate in the low byte of a word" },
	{ "0A 80 FF FF FF FF", "eori.l\t#-1, %d0", "0000 1010 10 000 000" },
	{ "0C 10 00 0A", "cmpi.b\t#10, (%a0)", "0000 1100 00 010 000" },
	{ "0C BA 00 00 00 00 00 08", "cmpi.l\t#0, 8(%pc)", "cmpi takes the program counter modes; the immediate comes before the displacement" },
	{ "06 68 00 01 00 04", "addi.w\t#1, 4(%a0)", "immediate word, then the displacement word" },
	{ "02 39 00 01 00 00 10 00", "andi.b\t#1, 4096", "immediate word then the absolute long" },

	/* The bit operations: 0000 rrr 1 type ea (dynamic), 0000 1000 type ea then the bit number (static). */
	{ "03 00", "btst\t%d1, %d0", "0000 001 1 00 000 000" },
	{ "01 D0", "bset\t%d0, (%a0)", "0000 000 1 11 010 000" },
	{ "01 90", "bclr\t%d0, (%a0)", "0000 000 1 10 010 000" },
	{ "01 50", "bchg\t%d0, (%a0)", "0000 000 1 01 010 000" },
	{ "01 3C 00 05", "btst\t%d0, #5", "btst takes an immediate destination, a byte" },
	{ "08 00 00 03", "btst\t#3, %d0", "0000 1000 00 000 000: bit number word 0003" },
	{ "08 D0 00 07", "bset\t#7, (%a0)", "0000 1000 11 010 000" },
	{ "08 A8 00 00 00 04", "bclr\t#0, 4(%a0)", "0000 1000 10 101 000: the bit number word, then the displacement" },
	{ "08 3A 00 01 00 08", "btst\t#1, 8(%pc)", "btst takes the program counter modes" },
	{ "08 40 00 1F", "bchg\t#31, %d0", "0000 1000 01 000 000" },

	/* The register shifts and rotates: 1110 count dr size i/r type reg. */
	{ "E5 88", "lsl.l\t#2, %d0", "1110 010 1 10 0 01 000: count 2, left, long, immediate count, type 01 logical" },
	{ "E2 43", "asr.w\t#1, %d3", "1110 001 0 01 0 00 011" },
	{ "E2 AA", "lsr.l\t%d1, %d2", "1110 001 0 10 1 01 010: i/r set, the count is in d1" },
	{ "E1 08", "lsl.b\t#8, %d0", "count field 000 is 8" },
	{ "E3 98", "rol.l\t#1, %d0", "1110 001 1 10 0 11 000: type 11 is rotate" },
	{ "E8 58", "ror.w\t#4, %d0", "1110 100 0 01 0 11 000" },
	{ "E3 90", "roxl.l\t#1, %d0", "type 10 is rotate with extend" },
	{ "E0 31", "roxr.b\t%d0, %d1", "1110 000 0 00 1 10 001" },
	{ "E7 80", "asl.l\t#3, %d0", "1110 011 1 10 0 00 000" },

	/* The memory shifts and rotates: 1110 0 type dr 11 ea, one word operand. */
	{ "E2 D0", "lsr.w\t(%a0)", "1110 001 0 11 010 000: type 01 logical, right" },
	{ "E1 E9 00 04", "asl.w\t4(%a1)", "1110 000 1 11 101 001: type 00 arithmetic, left" },
	{ "E6 D8", "ror.w\t(%a0)+", "1110 011 0 11 011 000: type 11 rotate, right" },
	{ "E5 D0", "roxl.w\t(%a0)", "1110 010 1 11 010 000: type 10 rotate with extend, left" },

	/* The long multiplications and divisions: an extension word with the registers. */
	{ "4C 01 08 00", "muls.l\t%d1, %d0", "0100 1100 00 000 001; ext 0 000 1 0 00 0000 0 000: signed, 32-bit result" },
	{ "4C 10 20 00", "mulu.l\t(%a0), %d2", "ext 0 010 0 0: unsigned, Dl = d2" },
	{ "4C 01 2C 03", "muls.l\t%d1, %d3:%d2", "ext 0 010 1 1 000 0000 0 011: signed, 64-bit result Dh:Dl = d3:d2" },
	{ "4C 03 04 01", "mulu.l\t%d3, %d1:%d0", "ext 0 000 0 1 ... 001: unsigned 64-bit, Dh = d1" },
	{ "4C 41 08 00", "divs.l\t%d1, %d0", "0100 1100 01 000 001; ext 0 000 1 0 ... 000: signed 32/32, Dr = Dq" },
	{ "4C 41 00 00", "divu.l\t%d1, %d0", "unsigned" },
	{ "4C 41 08 02", "divsl.l\t%d1, %d2:%d0", "ext Dq = d0, Dr = d2 with the size bit clear: divsl, remainder d2" },
	{ "4C 41 20 03", "divul.l\t%d1, %d3:%d2", "unsigned, Dq = d2, Dr = d3" },
	{ "4C 41 2C 03", "divs.l\t%d1, %d3:%d2", "size bit set: 64/32, Dr:Dq = d3:d2" },
	{ "4C 3C 00 00 00 00 00 03", "mulu.l\t#3, %d0", "the extension word, then the immediate long" },
	{ "4C 7C 08 00 00 00 00 0A", "divs.l\t#10, %d0", "the extension word, then the immediate long" },

	/* MOVEM: 0100 1 dr 001 size ea, the register mask word before the extension words. */
	{ "48 E7 3C 00", "movem.l\t%d2-%d5, -(%sp)", "0100 1000 11 100 111; pre-decrement mask is reversed: bit 15 is d0, so d2-d5 are bits 13-10" },
	{ "4C DF 00 3C", "movem.l\t(%sp)+, %d2-%d5", "0100 1100 11 011 111; the normal mask: bit 0 is d0, so d2-d5 are bits 2-5" },
	{ "48 E7 3F 3E", "movem.l\t%d2-%d7/%a2-%a6, -(%sp)", "reversed mask 3F3E: bits 13-8 are d2-d7, bits 5-1 are a2-a6" },
	{ "4C DF 7C FC", "movem.l\t(%sp)+, %d2-%d7/%a2-%a6", "normal mask 7CFC: bits 2-7 and 10-14" },
	{ "48 90 00 01", "movem.w\t%d0, (%a0)", "0100 1000 10 010 000: word, mask bit 0" },
	{ "48 EA 03 00 00 08", "movem.l\t%a0-%a1, 8(%a2)", "mask bits 8 and 9 are a0 and a1; the mask word is before the displacement" },
	{ "48 D0 C0 00", "movem.l\t%a6-%sp, (%a0)", "mask bits 14 and 15 are a6 and a7" },
	{ "48 D0 01 80", "movem.l\t%d7/%a0, (%a0)", "mask bits 7 and 8 are d7 and a0: a range does not cross from d7 to a0" },
	{ "48 D0 00 05", "movem.l\t%d0/%d2, (%a0)", "mask bits 0 and 2 are not consecutive" },
	{ "4C FA 00 03 00 10", "movem.l\t16(%pc), %d0-%d1", "memory to registers takes the program counter modes" },
	{ "48 F9 00 07 00 00 10 00", "movem.l\t%d0-%d2, 4096", "register to memory: absolute long" },
	{ "4C D0 00 01", "movem.l\t(%a0), %d0", "memory to registers" },
	{ "4C 90 80 01", "movem.w\t(%a0), %d0/%sp", "word, mask bits 0 and 15: a7 alone is %sp" },

	/* The floating-point instructions: 1111 001 000 ea, then the command word. */
	{ "F2 00 04 22", "fadd.x\t%fp1, %fp0", "cmd 000 R/M0 001 000 0100010: source fp1, destination fp0, opmode 22" },
	{ "F2 10 54 22", "fadd.d\t(%a0), %fp0", "cmd 010 101 000 0100010: R/M set, format 101 is double" },
	{ "F2 10 54 80", "fmove.d\t(%a0), %fp1", "cmd 010 101 001 0000000: destination fp1" },
	{ "F2 00 40 00", "fmove.l\t%d0, %fp0", "cmd 010 000 000 0000000: format 000 is long, a data register source" },
	{ "F2 2E 44 00 00 08", "fmove.s\t8(%a6), %fp0", "ea 101:110 is 8(%a6); format 001 single; the displacement word follows the command word" },
	{ "F2 00 05 00", "fmove.x\t%fp1, %fp2", "cmd 000 0 001 010 0000000: register to register, source fp1, destination fp2" },
	{ "F2 00 05 28", "fsub.x\t%fp1, %fp2", "opmode 28" },
	{ "F2 00 0C 23", "fmul.x\t%fp3, %fp0", "source 011 gives 0C00, opmode 23" },
	{ "F2 00 04 20", "fdiv.x\t%fp1, %fp0", "opmode 20" },
	{ "F2 00 04 1A", "fneg.x\t%fp1, %fp0", "opmode 1A" },
	{ "F2 00 04 18", "fabs.x\t%fp1, %fp0", "opmode 18" },
	{ "F2 00 04 04", "fsqrt.x\t%fp1, %fp0", "opmode 04" },
	{ "F2 00 04 38", "fcmp.x\t%fp1, %fp0", "opmode 38" },
	{ "F2 00 04 3A", "ftst.x\t%fp1", "opmode 3A: a test has the source only, the destination field is zero" },
	{ "F2 00 04 01", "fint.x\t%fp1, %fp0", "opmode 01" },
	{ "F2 00 04 03", "fintrz.x\t%fp1, %fp0", "opmode 03" },
	{ "F2 00 05 0E", "fsin.x\t%fp1, %fp2", "opmode 0E, destination fp2" },
	{ "F2 00 04 1D", "fcos.x\t%fp1, %fp0", "opmode 1D" },
	{ "F2 00 04 14", "flogn.x\t%fp1, %fp0", "opmode 14" },
	{ "F2 00 04 10", "fetox.x\t%fp1, %fp0", "opmode 10" },
	{ "F2 00 04 0A", "fatan.x\t%fp1, %fp0", "opmode 0A" },
	{ "F2 00 04 21", "fmod.x\t%fp1, %fp0", "opmode 21" },
	{ "F2 00 04 25", "frem.x\t%fp1, %fp0", "opmode 25" },
	{ "F2 00 04 26", "fscale.x\t%fp1, %fp0", "opmode 26" },
	{ "F2 00 04 24", "fsgldiv.x\t%fp1, %fp0", "opmode 24" },
	{ "F2 00 04 27", "fsglmul.x\t%fp1, %fp0", "opmode 27" },
	{ "F2 00 05 B2", "fsincos.x\t%fp1, %fp2:%fp3", "opmode 0110 ccc with ccc = 2 the cosine register, destination field 3 the sine register: 0400 + 0180 + 30 + 2" },
	{ "F2 00 5C 00", "fmovecr.x\t#0, %fp0", "cmd 010 111 000 0000000: format 111 with R/M set is the constant ROM, offset 0" },
	{ "F2 00 5C 8B", "fmovecr.x\t#11, %fp1", "destination fp1 (0080), offset 0B" },
	{ "F2 00 04 62", "fsadd.x\t%fp1, %fp0", "the single precision forms set bit 6 of the opmode: 62" },
	{ "F2 00 04 66", "fdadd.x\t%fp1, %fp0", "66" },
	{ "F2 00 04 40", "fsmove.x\t%fp1, %fp0", "40" },
	{ "F2 00 04 44", "fdmove.x\t%fp1, %fp0", "44" },
	{ "F2 00 04 63", "fsmul.x\t%fp1, %fp0", "63" },
	{ "F2 00 04 67", "fdmul.x\t%fp1, %fp0", "67" },
	{ "F2 00 04 60", "fsdiv.x\t%fp1, %fp0", "60" },
	{ "F2 00 04 64", "fddiv.x\t%fp1, %fp0", "64" },
	{ "F2 00 04 68", "fssub.x\t%fp1, %fp0", "68" },
	{ "F2 00 04 6C", "fdsub.x\t%fp1, %fp0", "6C" },
	{ "F2 00 04 5A", "fsneg.x\t%fp1, %fp0", "5A" },
	{ "F2 00 04 5E", "fdneg.x\t%fp1, %fp0", "5E" },
	{ "F2 00 04 58", "fsabs.x\t%fp1, %fp0", "58" },
	{ "F2 00 04 5C", "fdabs.x\t%fp1, %fp0", "5C" },
	{ "F2 00 04 41", "fssqrt.x\t%fp1, %fp0", "41" },
	{ "F2 00 04 45", "fdsqrt.x\t%fp1, %fp0", "45" },

	/* The floating-point source formats: 000 L, 001 S, 010 X, 100 W, 101 D, 110 B. */
	{ "F2 3C 44 22 3F 80 00 00", "fadd.s\t#0x3f800000, %fp0", "ea 111:100 immediate; format 001 single: one long word of bits" },
	{ "F2 3C 54 22 3F F0 00 00 00 00 00 00", "fadd.d\t#0x3ff0000000000000, %fp0", "format 101 double: two long words" },
	{ "F2 3C 48 22 3F FF 00 00 80 00 00 00 00 00 00 00", "fadd.x\t#0x3fff00008000000000000000, %fp0", "format 010 extended: three long words" },
	{ "F2 3C 40 00 00 00 00 05", "fmove.l\t#5, %fp0", "format 000 long immediate" },
	{ "F2 3C 50 00 FF FE", "fmove.w\t#-2, %fp0", "format 100 word immediate" },
	{ "F2 3C 58 00 00 05", "fmove.b\t#5, %fp0", "format 110 byte immediate in the low byte of a word" },
	{ "F2 00 44 22", "fadd.s\t%d0, %fp0", "a data register is a source for the single and integer formats" },
	{ "F2 00 44 00", "fmove.s\t%d0, %fp0", "single from a data register" },
	{ "F2 3A 48 22 00 08", "fadd.x\t8(%pc), %fp0", "ea 111:010 program counter relative, extended" },
	{ "F2 1F 48 22", "fadd.x\t(%sp)+, %fp0", "ea 011:111" },
	{ "F2 27 48 22", "fadd.x\t-(%sp), %fp0", "ea 100:111" },
	{ "F2 28 48 22 00 10", "fadd.x\t16(%a0), %fp0", "ea 101:000" },
	{ "F2 39 48 22 00 00 10 00", "fadd.x\t4096, %fp0", "ea 111:001" },
	{ "F2 30 48 22 08 04", "fadd.x\t(4,%a0,%d0.l*1), %fp0", "ea 110:000, index extension word 0804" },

	/* FMOVE of a register to memory: cmd 011 format source-register k-factor. */
	{ "F2 27 68 00", "fmove.x\t%fp0, -(%sp)", "cmd 011 010 000 0000000: format 010 extended, ea 100:111" },
	{ "F2 10 75 00", "fmove.d\t%fp2, (%a0)", "cmd 011 101 010 0000000: format 101 double, source fp2" },
	{ "F2 01 60 00", "fmove.l\t%fp0, %d1", "format 000 long to a data register" },
	{ "F2 01 64 00", "fmove.s\t%fp0, %d1", "format 001 single to a data register" },
	{ "F2 01 70 80", "fmove.w\t%fp1, %d1", "format 100 word, source fp1 (0080)" },
	{ "F2 01 78 00", "fmove.b\t%fp0, %d1", "format 110 byte" },

	/* FMOVE and FMOVEM of the control registers: cmd 100 dr select, select 100 FPCR 010 FPSR 001 FPIAR. */
	{ "F2 00 90 00", "fmove.l\t%d0, %fpcr", "cmd 100 0 100 0..: dr 0 is ea to the register" },
	{ "F2 00 B0 00", "fmove.l\t%fpcr, %d0", "cmd 101 1 ..: dr 1" },
	{ "F2 27 A8 00", "fmove.l\t%fpsr, -(%sp)", "select 010 is FPSR" },
	{ "F2 10 84 00", "fmove.l\t(%a0), %fpiar", "select 001 is FPIAR" },
	{ "F2 08 84 00", "fmove.l\t%a0, %fpiar", "an address register only with FPIAR alone" },
	{ "F2 27 B8 00", "fmovem.l\t%fpcr/%fpsr, -(%sp)", "select 110: two registers, written in the order control then status" },
	{ "F2 1F 9C 00", "fmovem.l\t(%sp)+, %fpcr/%fpsr/%fpiar", "select 111, dr 0, ea 011:111" },
	{ "F2 3C 90 00 00 00 00 10", "fmove.l\t#16, %fpcr", "ea 111:100 immediate long" },

	/* FMOVEM of the data registers: cmd 11 dr mode 000 list. */
	{ "F2 27 E0 FC", "fmovem.x\t%fp2-%fp7, -(%sp)", "cmd 111 00 000 11111100: mode 00 static pre-decrement, bit n is fpn, so bits 7-2 are fp7-fp2" },
	{ "F2 1F D0 3F", "fmovem.x\t(%sp)+, %fp2-%fp7", "cmd 110 10 000 00111111: dr 0, mode 10 static post-increment: bit 7 is fp0, so bits 5-0 are fp2-fp7" },
	{ "F2 10 F0 90", "fmovem.x\t%fp0/%fp3, (%a0)", "dr 1, mode 10: bit 7 is fp0 and bit 4 is fp3" },
	{ "F2 27 E8 10", "fmovem.x\t%d1, -(%sp)", "mode 01 dynamic pre-decrement: the list field 0 rrr 0000 names d1" },
	{ "F2 18 D8 20", "fmovem.x\t(%a0)+, %d2", "mode 11 dynamic post-increment: list 0010 0000 names d2" },
	{ "F2 10 D0 80", "fmovem.x\t(%a0), %fp0", "dr 0, mode 10: bit 7 is fp0" },
	{ "F2 27 E0 01", "fmovem.x\t%fp0, -(%sp)", "pre-decrement: bit 0 is fp0" },
	{ "F2 27 E0 80", "fmovem.x\t%fp7, -(%sp)", "pre-decrement: bit 7 is fp7" },
	{ "F2 10 F0 01", "fmovem.x\t%fp7, (%a0)", "post-increment list: bit 0 is fp7" },

	/* The floating-point conditional branch and set: the 6-bit predicate. */
	{ "F2 81 00 10", "fbeq.w\t.+18", "1111 001 010 000 001: type 010 word, predicate 000001 is eq; displacement 0010" },
	{ "F2 CE 00 00 01 00", "fbne.l\t.+258", "type 011 long, predicate 001110 is ne" },
	{ "F2 8F 00 04", "fbt.w\t.+6", "predicate 001111 is t" },
	{ "F2 80 00 04", "fbf.w\t.+6", "predicate 000000 is f" },
	{ "F2 80 00 00", "fnop", "a false branch by a word displacement of zero is fnop" },
	{ "F2 C0 00 00 00 00", "fbf.l\t.+2", "long displacement zero is not fnop" },
	{ "F2 97 00 08", "fbgle.w\t.+10", "predicate 010111 is gle" },
	{ "F2 9F 00 08", "fbst.w\t.+10", "predicate 011111 is st" },
	{ "F2 81 FF F0", "fbeq.w\t.-14", "displacement FFF0 is -16" },
	{ "F2 82 00 08", "fbogt.w\t.+10", "predicate 000010 is ogt" },
	{ "F2 90 00 08", "fbsf.w\t.+10", "predicate 010000 is sf" },
	{ "F2 40 00 01", "fseq\t%d0", "type 001 with mode 000: fscc, predicate word 0001 is eq" },
	{ "F2 50 00 0E", "fsne\t(%a0)", "ea 010:000, predicate 0E is ne" },
	{ "F2 40 00 11", "fsseq\t%d0", "predicate 10001 is signaling eq" },
	{ "F2 67 00 0F", "fst\t-(%sp)", "ea 100:111, predicate 0F is t" },
	{ "F2 40 00 12", "fsgt\t%d0", "predicate 10010 is gt" }
};

/*
 * The encodings that mean the same as a form that is more usual, or that a compiler does not write.
 *
 * Values referenced: [M68KPRM] 8 (the instruction formats), 2.1 (the brief and full extension words) and the pages of the instructions named in each row.
 */
static const struct dec_vector short_vectors[] = {
	{ "60 00 00 00", "bra.w\t.+2", "an 8-bit displacement of 00 means a 16-bit displacement follows (an unresolved .s branch is written 6000)" },
	{ "62 00 00 06", "bhi.w\t.+8", "the same for a conditional branch" },
	{ "60 02", "bra.s\t.+4", "a short branch over one word" },
	{ "50 80", "addq.l\t#8, %d0", "addq data 000 is 8" },
	{ "E1 08", "lsl.b\t#8, %d0", "shift count field 000 is 8" },
	{ "20 30 01 60 00 00", "move.l\t(0,%a0), %d0", "a full extension word with index suppress and a zero word displacement is the same address as (%a0)" },
	{ "20 30 01 50", "move.l\t(0,%a0), %d0", "a full extension word with index suppress and a null displacement" },
	{ "20 3B 01 50", "move.l\t(0,%pc), %d0", "the same on the program counter" },
	{ "20 30 19 10", "move.l\t(0,%a0,%d1.l*1), %d0", "a full extension word with a null base displacement is the brief form with displacement 0" },
	{ "20 30 19 20 00 08", "move.l\t(8,%a0,%d1.l*1), %d0", "a full extension word with a word displacement that fits in 8 bits" },
	{ "20 30 19 30 00 00 00 08", "move.l\t(8,%a0,%d1.l*1), %d0", "a full extension word with a long displacement that fits in 8 bits" },
	{ "20 30 01 70 00 00 00 08", "move.l\t(8,%a0), %d0", "index suppress with a long displacement that fits in 16 bits" },
	{ "20 68 00 00", "movea.l\t0(%a0), %a0", "a zero d16 displacement is written 0(%a0)" },
	{ "20 10", "move.l\t(%a0), %d0", "(An) has no displacement" },
	{ "D0 BC 00 00 00 00", "add.l\t#0, %d0", "add with an immediate source: the encoder may write addi" },
	{ "06 80 00 00 00 00", "addi.l\t#0, %d0", "addi" },
	{ "4A 80", "tst.l\t%d0", "tst" },
	{ "B0 BC 00 00 00 00", "cmp.l\t#0, %d0", "cmp with an immediate source: the encoder may write cmpi" },
	{ "20 3C 00 00 00 00", "move.l\t#0, %d0", "a zero long immediate: the encoder may write moveq or clr" },
	{ "10 3C 00 00", "move.b\t#0, %d0", "byte immediate 0" },
	{ "70 FF", "moveq\t#-1, %d0", "moveq" },
	{ "48 90 00 01", "movem.w\t%d0, (%a0)", "movem to a control mode" },
	{ "48 A7 80 00", "movem.w\t%d0, -(%sp)", "the pre-decrement mask 8000 is d0" },
	{ "4C DF 00 01", "movem.l\t(%sp)+, %d0", "the post-increment mask 0001 is d0" },
	{ "F2 00 04 00", "fmove.x\t%fp1, %fp0", "a register-to-register fmove" },
	{ "F2 00 00 00", "fmove.x\t%fp0, %fp0", "the source and destination are the same register" },
	{ "F2 00 04 3A", "ftst.x\t%fp1", "ftst" },
	{ "F2 01 90 00", "fmove.l\t%d1, %fpcr", "a data register with FPCR alone" },
	{ "F2 08 84 00", "fmove.l\t%a0, %fpiar", "an address register with FPIAR alone" },
	{ "F2 00 80 00", NULL, "no control register selected is refused" },
	{ "F2 1F 90 00", "fmove.l\t(%sp)+, %fpcr", "one control register in memory is an fmove" },
	{ "F2 81 00 00", "fbeq.w\t.+2", "an fbcc whose displacement is zero is not an fnop" },
	{ "F2 C0 00 00 00 04", "fbf.l\t.+6", "a long false branch is not fnop" }
};

/*
 * Byte strings the decoder must refuse, with why.
 *
 * Values referenced: [M68KPRM] 8 and the pages of each instruction named (an addressing mode the instruction does not take, a reserved bit, an instruction outside the subset).
 */
static const struct dec_vector reject_vectors[] = {
	{ "", NULL, "no bytes" },
	{ "20", NULL, "one byte of a word" },
	{ "4E 73", NULL, "rte is privileged" },
	{ "4E 72 27 00", NULL, "stop is privileged" },
	{ "4E 70", NULL, "reset is privileged" },
	{ "4E 7B 00 00", NULL, "movec is privileged" },
	{ "4E 60", NULL, "move to usp is privileged" },
	{ "40 C0", NULL, "move from sr" },
	{ "46 C0", NULL, "move to sr" },
	{ "44 C0", NULL, "move to ccr" },
	{ "00 7C 00 00", NULL, "ori to sr" },
	{ "00 3C 00 00", NULL, "ori to ccr" },
	{ "02 7C 00 00", NULL, "andi to sr" },
	{ "0A 3C 00 00", NULL, "eori to ccr" },
	{ "A0 00", NULL, "group 1010 is unassigned" },
	{ "4A C0", NULL, "tas is outside the subset" },
	{ "4E 76", NULL, "trapv is outside the subset" },
	{ "4E 77", NULL, "rtr is outside the subset" },
	{ "4E 74 00 00", NULL, "rtd is outside the subset" },
	{ "48 48", NULL, "bkpt is outside the subset" },
	{ "41 80", NULL, "chk is outside the subset" },
	{ "01 08 00 00", NULL, "movep is outside the subset" },
	{ "0A FC 00 00 00 00", NULL, "cas.b with the immediate effective address 111:100 is no memory alterable mode" },
	{ "0C FC 80 40 90 80", NULL, "cas2.w (0000 1 10 0 11 111 100) is outside the subset" },
	{ "0E FC 00 40 00 41", NULL, "cas2.l (0000 1 11 0 11 111 100) is outside the subset" },
	{ "0A C0 00 00", NULL, "cas on a data register: only memory alterable modes" },
	{ "0C C8 00 00", NULL, "cas on an address register: only memory alterable modes" },
	{ "0E FA 00 00 00 00", NULL, "cas on d16(PC): not alterable" },
	{ "0E FB 00 00 00 00", NULL, "cas on (d8,PC,Xn): not alterable" },
	{ "0A D0 80 00", NULL, "cas with bit 15 of the register word set" },
	{ "0A D0 02 00", NULL, "cas with bit 9 of the register word set" },
	{ "0A D0 00 08", NULL, "cas with bit 3 of the register word set" },
	{ "E8 C0 00 00", NULL, "bftst is outside the subset" },
	{ "C1 00", NULL, "abcd is outside the subset" },
	{ "81 00", NULL, "sbcd is outside the subset" },
	{ "B3 08", NULL, "cmpm is outside the subset" },
	{ "C1 41", NULL, "exg is outside the subset" },
	{ "48 00", NULL, "nbcd is outside the subset" },
	{ "71 00", NULL, "moveq with bit 8 set" },
	{ "10 08", NULL, "move.b from an address register" },
	{ "10 40", NULL, "movea.b does not exist" },
	{ "29 C0", NULL, "move to an immediate destination" },
	{ "25 C0 00 00", NULL, "move to a program counter destination" },
	{ "41 D8", NULL, "lea of a post-increment mode" },
	{ "41 C0", NULL, "lea of a data register" },
	{ "4E A0", NULL, "jsr of a pre-decrement mode" },
	{ "4E 80", NULL, "jsr of a data register" },
	{ "42 88", NULL, "clr of an address register" },
	{ "4A 08", NULL, "tst.b of an address register" },
	{ "44 BC 00 00 00 00", NULL, "neg of an immediate" },
	{ "52 08", NULL, "addq.b to an address register" },
	{ "50 7A 00 00", NULL, "addq to a program counter mode" },
	{ "57 FC", NULL, "trapcc is outside the subset" },
	{ "D0 08", NULL, "add.b from an address register" },
	{ "C0 88", NULL, "and from an address register" },
	{ "B0 08", NULL, "cmp.b from an address register" },
	{ "06 88 00 00 00 01", NULL, "addi to an address register" },
	{ "0C C0", NULL, "cmpi with size 3" },
	{ "00 01 01 03", NULL, "a byte immediate whose high byte is not zero" },
	{ "10 3C 01 00", NULL, "a byte immediate whose high byte is not zero (move)" },
	{ "08 00 01 03", NULL, "a bit number whose high byte is not zero" },
	{ "03 08", NULL, "btst with an address register (the movep encoding)" },
	{ "01 FC 00 00", NULL, "bset of an immediate" },
	{ "E2 C0", NULL, "a memory shift of a data register" },
	{ "4C 01 88 00", NULL, "a long multiplication with a reserved bit (bit 15)" },
	{ "4C 01 08 08", NULL, "a long multiplication with a reserved bit (bit 3)" },
	{ "4C 01 08 01", NULL, "a 32-bit multiplication with a high register" },
	{ "48 D0 00 00", NULL, "movem with an empty mask" },
	{ "4C E0 00 01", NULL, "movem from memory with a pre-decrement mode" },
	{ "48 D8 00 01", NULL, "movem to memory with a post-increment mode" },
	{ "48 FA 00 01 00 00", NULL, "movem to a program counter mode" },
	{ "20 30 01 11", NULL, "a memory indirect full extension word" },
	{ "20 30 01 90 00 00", NULL, "a full extension word that suppresses the base register" },
	{ "20 30 01 00", NULL, "a full extension word with the reserved base displacement size 00" },
	{ "20 30 01 18", NULL, "a full extension word with bit 3 set" },
	{ "20 30 11 50", NULL, "a full extension word that suppresses the index but names an index register" },
	{ "20 38", NULL, "an absolute short address that is missing" },
	{ "20 3F", NULL, "mode 111 register 7 names nothing" },
	{ "F0 00 00 00", NULL, "coprocessor 0 (the memory management unit) is outside the subset" },
	{ "F4 00", NULL, "the 68040 cache and move16 instructions are outside the subset" },
	{ "F6 00 00 00", NULL, "coprocessor 3 is outside the subset" },
	{ "F3 10", NULL, "fsave is privileged" },
	{ "F3 50", NULL, "frestore is privileged" },
	{ "F2 08 00 00 00 00", NULL, "fdbcc is outside the subset" },
	{ "F2 7C 00 00", NULL, "ftrapcc is outside the subset" },
	{ "F2 40 01 00", NULL, "fscc with a reserved bit in the predicate word" },
	{ "F2 40 00 21", NULL, "fscc with predicate bit 5 set" },
	{ "F2 A1 00 00", NULL, "fbcc with predicate bit 5 set" },
	{ "F2 00 24 00", NULL, "a floating-point command with bit 13 set and the R/M bit clear" },
	{ "F2 00 04 05", NULL, "an unassigned floating-point opmode" },
	{ "F2 01 04 22", NULL, "a register-to-register operation with a nonzero effective address" },
	{ "F2 00 04 BA", NULL, "ftst with a nonzero destination field" },
	{ "F2 00 48 22", NULL, "an extended source in a data register" },
	{ "F2 00 54 22", NULL, "a double source in a data register" },
	{ "F2 08 48 22", NULL, "an address register floating-point source" },
	{ "F2 10 4C 22", NULL, "a packed decimal source" },
	{ "F2 10 6C 00", NULL, "a packed decimal destination" },
	{ "F2 01 74 00", NULL, "a double destination in a data register" },
	{ "F2 10 64 01", NULL, "fmove to memory with a nonzero k-factor field" },
	{ "F2 3C 64 00 00 00 00 00", NULL, "fmove to an immediate" },
	{ "F2 01 5C 00", NULL, "fmovecr with a nonzero effective address" },
	{ "F2 00 B8 00", NULL, "several control registers to a data register" },
	{ "F2 00 98 00", NULL, "a control register move with no register selected: select 110 to a data register" },
	{ "F2 00 90 01", NULL, "a control register move with a reserved bit" },
	{ "F2 08 90 00", NULL, "an address register with FPCR" },
	{ "F2 27 C0 FC", NULL, "a static pre-decrement list from memory" },
	{ "F2 10 E0 FC", NULL, "a pre-decrement list with a control mode" },
	{ "F2 27 F0 FC", NULL, "a post-increment list with the pre-decrement mode" },
	{ "F2 27 E1 FC", NULL, "an fmovem list with a reserved bit (bit 8)" },
	{ "F2 27 E0 00", NULL, "an empty fmovem list" },
	{ "F2 27 E8 11", NULL, "a dynamic fmovem list with a reserved bit" },
	{ "F2 00 F0 80", NULL, "fmovem of a data register" },
	{ "F2 1F E0 FC", NULL, "a static pre-decrement list with a post-increment mode" }
};

/*
 * The names of the 16 integer conditions, written here again from the table of the manual for the condition tests.
 *
 * Values referenced: [M68KPRM] 3.6 Table 3-19.
 */
static const char *const condition_names[16] = {
	"t", "f", "hi", "ls", "cc", "cs", "ne", "eq",
	"vc", "vs", "pl", "mi", "ge", "lt", "gt", "le"
};

/*
 * The names of the 32 floating-point conditions, written here again from the table of the manual.
 *
 * Values referenced: [M68KPRM] 8 Table 8-1.
 */
static const char *const fp_condition_names[32] = {
	"f", "eq", "ogt", "oge", "olt", "ole", "ogl", "or",
	"un", "ueq", "ugt", "uge", "ult", "ule", "ne", "t",
	"sf", "seq", "gt", "ge", "lt", "le", "gl", "gle",
	"ngle", "ngl", "nle", "nlt", "nge", "ngt", "sne", "st"
};

/*
 * Runs every test.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_dec_table();
	test_dec_conditions();
	test_dec_short_forms();
	test_dec_truncated();
	test_dec_text_size();
	test_dec_reject();
	test_dec_sweep();
	test_dec_random_bytes();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_m68k_dec");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

/*
 * Parses hex bytes separated by spaces into out and returns the count.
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
				out[count] = (unsigned char)value;
				count++;
				value = 0;
				in_byte = 0;
			}
			continue;
		}
		value = value * 16 + (unsigned)digit;
		if (in_byte) {
			out[count] = (unsigned char)value;
			count++;
			value = 0;
			in_byte = 0;
		} else {
			in_byte = 1;
		}
	}

	/* Succeeded: reports how many bytes were read. */
	return count;
}

/*
 * Copies bytes into a heap block of exactly that size, so that a read past the end is caught by the sanitizers.
 */
static unsigned char *
exact_copy(
	const unsigned char *bytes,
	unsigned count)
{
	unsigned char *copy;

	/* Allocates at least one byte so that an empty copy is a valid block. */
	copy = malloc(count == 0 ? 1U : (size_t)count);
	if (copy == NULL) {
		fprintf(stderr, "test_m68k_dec: out of memory\n");
		exit(2);
	}

	/* Copies the bytes. */
	if (count > 0)
		memcpy(copy, bytes, count);

	/* Succeeded: the copy is ready. */
	return copy;
}

/*
 * Decodes one vector and compares the text and the length (or the refusal).
 */
static void
check_vector(
	const struct dec_vector *vector)
{
	unsigned char bytes[INSTRUCTION_SIZE];
	unsigned char *exact;
	char text[TEXT_SIZE];
	unsigned count;
	unsigned inst_length;
	int status;

	/* Reads the vector's bytes and decodes a block of exactly that size. */
	count = hex_bytes(vector->bytes, bytes);
	exact = exact_copy(bytes, count);
	inst_length = 12345;
	status = m68kdec_decode(exact, count, text, sizeof(text), &inst_length);
	free(exact);

	/* A refusal vector must be refused, and a decoded one must decode to its text and length. */
	if (vector->text == NULL) {
		if (status == 0)
			printf("  vector %s decoded to %s\n", vector->bytes, text);
		CHECK(status == -1);
		return;
	}
	if (status != 0 || strcmp(text, vector->text) != 0 || inst_length != count)
		printf("  vector %s (%s)\n", vector->bytes, vector->derivation);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_STR(text, vector->text);
		CHECK_U64(inst_length, count);
	}
}

/*
 * Checks what any successful decode must satisfy for these bytes.
 */
static void
check_invariants(
	const unsigned char *bytes,
	size_t length)
{
	unsigned char *exact;
	char text[TEXT_SIZE];
	char again[TEXT_SIZE];
	unsigned inst_length;
	unsigned second_length;
	size_t index;
	int status;
	int second;

	/* Decodes a block of exactly the length so that a read past the end is caught. */
	exact = exact_copy(bytes, (unsigned)length);
	status = m68kdec_decode(exact, length, text, sizeof(text), &inst_length);
	free(exact);

	/* A refusal leaves nothing to check. */
	if (status != 0) {
		CHECK(status == -1);
		return;
	}

	/* The length is even, at least a word, and within what was given. */
	CHECK((inst_length & 1U) == 0);
	CHECK(inst_length >= 2);
	CHECK((size_t)inst_length <= length);

	/* The text starts with a lowercase mnemonic and holds only printable characters and the tab. */
	CHECK(text[0] >= 'a' && text[0] <= 'z');
	for (index = 0;
	     text[index] != '\0';
	     index++) {
		CHECK((text[index] >= ' ' && text[index] <= '~') || text[index] == '\t');
		if (index > TEXT_SIZE - 2)
			break;
	}

	/* The same instruction decoded from exactly its own bytes gives the same text and length. */
	exact = exact_copy(bytes, inst_length);
	second = m68kdec_decode(exact, inst_length, again, sizeof(again), &second_length);
	free(exact);
	CHECK(second == 0);
	if (second == 0) {
		CHECK_STR(again, text);
		CHECK_U64(second_length, inst_length);
	}

	/* One word less is not the whole instruction. */
	exact = exact_copy(bytes, inst_length - 2);
	second = m68kdec_decode(exact, inst_length - 2, again, sizeof(again), &second_length);
	free(exact);
	CHECK(second == -1);
}

/*
 * Decodes the worked vectors.
 */
static void
test_dec_table(void)
{
	size_t index;
	size_t count;
	const struct dec_vector *vector;

	/* Checks each vector. */
	count = sizeof(table_vectors) / sizeof(table_vectors[0]);
	for (index = 0;
	     index < count;
	     index++) {
		vector = &table_vectors[index];
		check_vector(vector);
	}

	/* Checks that the table is as large as it must be. */
	CHECK((unsigned long)count >= TABLE_MINIMUM);
}

/*
 * Decodes the instructions that carry a condition with every condition.
 *
 * The first words are built from the formats: Bcc 0110 cccc, Scc 0101 cccc 11, DBcc 0101 cccc 11001, FBcc 1111 0010 10 pppppp, FScc 1111 0010 01 and a predicate word.
 */
static void
test_dec_conditions(void)
{
	unsigned char bytes[8];
	char expected[TEXT_SIZE];
	char text[TEXT_SIZE];
	unsigned condition;
	unsigned inst_length;
	int status;

	/* Checks every integer condition of the branch, the set and the decrement and branch. */
	for (condition = 0;
	     condition < 16;
	     condition++) {
		/* A short branch with displacement 04 goes to .+6 and the conditions 0 and 1 are bra and bsr. */
		bytes[0] = (unsigned char)(0x60 | condition);
		bytes[1] = 0x04;
		status = m68kdec_decode(bytes, 2, text, sizeof(text), &inst_length);
		CHECK_I64(status, 0);
		if (condition == 0) {
			strcpy(expected, "bra.s\t.+6");
		} else if (condition == 1) {
			strcpy(expected, "bsr.s\t.+6");
		} else {
			sprintf(expected, "b%s.s\t.+6", condition_names[condition]);
		}
		CHECK_STR(text, expected);

		/* The conditional set of d1. */
		bytes[0] = (unsigned char)(0x50 | condition);
		bytes[1] = 0xC1;
		status = m68kdec_decode(bytes, 2, text, sizeof(text), &inst_length);
		CHECK_I64(status, 0);
		sprintf(expected, "s%s\t%%d1", condition_names[condition]);
		CHECK_STR(text, expected);

		/* The decrement and branch on d2 with displacement 0006. */
		bytes[0] = (unsigned char)(0x50 | condition);
		bytes[1] = 0xCA;
		bytes[2] = 0x00;
		bytes[3] = 0x06;
		status = m68kdec_decode(bytes, 4, text, sizeof(text), &inst_length);
		CHECK_I64(status, 0);
		sprintf(expected, "db%s\t%%d2, .+8", condition_names[condition]);
		CHECK_STR(text, expected);
	}

	/* Checks every floating-point predicate of the branch and the set. */
	for (condition = 0;
	     condition < 32;
	     condition++) {
		/* A word branch with displacement 0004; the false branch with zero is fnop, so the displacement is not zero. */
		bytes[0] = 0xF2;
		bytes[1] = (unsigned char)(0x80 | condition);
		bytes[2] = 0x00;
		bytes[3] = 0x04;
		status = m68kdec_decode(bytes, 4, text, sizeof(text), &inst_length);
		CHECK_I64(status, 0);
		sprintf(expected, "fb%s.w\t.+6", fp_condition_names[condition]);
		CHECK_STR(text, expected);

		/* The set of d3 with the predicate word. */
		bytes[0] = 0xF2;
		bytes[1] = 0x43;
		bytes[2] = 0x00;
		bytes[3] = (unsigned char)condition;
		status = m68kdec_decode(bytes, 4, text, sizeof(text), &inst_length);
		CHECK_I64(status, 0);
		sprintf(expected, "fs%s\t%%d3", fp_condition_names[condition]);
		CHECK_STR(text, expected);
	}
}

/*
 * Decodes the short forms.
 */
static void
test_dec_short_forms(void)
{
	size_t index;
	size_t count;
	const struct dec_vector *vector;

	/* Checks each vector. */
	count = sizeof(short_vectors) / sizeof(short_vectors[0]);
	for (index = 0;
	     index < count;
	     index++) {
		vector = &short_vectors[index];
		check_vector(vector);
	}

	/* Checks that the table is as large as it must be. */
	CHECK((unsigned long)count >= SHORT_MINIMUM);
}

/*
 * Checks that every proper prefix of every worked vector is refused, and that decoding one never reads past the prefix.
 */
static void
test_dec_truncated(void)
{
	unsigned char bytes[INSTRUCTION_SIZE];
	unsigned char *exact;
	char text[TEXT_SIZE];
	unsigned count;
	unsigned prefix;
	unsigned inst_length;
	size_t index;
	size_t total;
	int status;

	/* Cuts every vector of the table and of the short forms to every shorter length. */
	for (total = 0;
	     total < 2;
	     total++) {
		const struct dec_vector *vectors;
		size_t vector_count;

		/* Chooses the table. */
		if (total == 0) {
			vectors = table_vectors;
			vector_count = sizeof(table_vectors) / sizeof(table_vectors[0]);
		} else {
			vectors = short_vectors;
			vector_count = sizeof(short_vectors) / sizeof(short_vectors[0]);
		}

		/* Cuts each vector that decodes. */
		for (index = 0;
		     index < vector_count;
		     index++) {
			if (vectors[index].text == NULL)
				continue;
			count = hex_bytes(vectors[index].bytes, bytes);
			for (prefix = 0;
			     prefix < count;
			     prefix++) {
				exact = exact_copy(bytes, prefix);
				status = m68kdec_decode(exact, prefix, text, sizeof(text), &inst_length);
				free(exact);
				if (status == 0)
					printf("  prefix of %u bytes of %s decoded to %s\n", prefix, vectors[index].bytes, text);
				CHECK(status == -1);
			}
		}
	}
}

/*
 * Checks that a text that does not fit is refused, at every size from zero to the text's length.
 */
static void
test_dec_text_size(void)
{
	unsigned char bytes[2];
	char text[TEXT_SIZE];
	unsigned inst_length;
	unsigned size;
	size_t length;
	int status;

	/* The text of 20 01 is "move.l", a tab, "%d1, %d0": 15 characters. */
	bytes[0] = 0x20;
	bytes[1] = 0x01;
	length = strlen("move.l\t%d1, %d0");
	for (size = 0;
	     size < length + 1;
	     size++) {
		status = m68kdec_decode(bytes, 2, text, size, &inst_length);
		CHECK(status == -1);
	}

	/* The exact size succeeds. */
	status = m68kdec_decode(bytes, 2, text, length + 1, &inst_length);
	CHECK_I64(status, 0);
	CHECK_STR(text, "move.l\t%d1, %d0");
}

/*
 * Checks the refusals.
 */
static void
test_dec_reject(void)
{
	size_t index;
	size_t count;
	const struct dec_vector *vector;

	/* Checks each vector. */
	count = sizeof(reject_vectors) / sizeof(reject_vectors[0]);
	for (index = 0;
	     index < count;
	     index++) {
		vector = &reject_vectors[index];
		check_vector(vector);
	}

	/* Checks that the table is as large as it must be. */
	CHECK((unsigned long)count >= REJECT_MINIMUM);
}

/*
 * Decodes every first word with several tails and checks what any decode satisfies.
 *
 * The tails are zeros, ones and a pattern, 34 bytes each, so that every extension word of every instruction is present.
 */
static void
test_dec_sweep(void)
{
	unsigned char bytes[36];
	unsigned long decoded;
	unsigned word;
	unsigned tail;
	unsigned index;

	/* Walks every first word. */
	decoded = 0;
	for (word = 0;
	     word < 65536U;
	     word++) {
		for (tail = 0;
		     tail < 3;
		     tail++) {
			bytes[0] = (unsigned char)(word >> 8);
			bytes[1] = (unsigned char)(word & 0xFFU);
			for (index = 2;
			     index < sizeof(bytes);
			     index++) {
				if (tail == 0) {
					bytes[index] = 0x00;
				} else if (tail == 1) {
					bytes[index] = 0xFF;
				} else {
					bytes[index] = (unsigned char)(0x15 + 0x37 * index);
				}
			}
			check_invariants(bytes, sizeof(bytes));
			if (tail == 0) {
				char text[TEXT_SIZE];
				unsigned inst_length;

				if (m68kdec_decode(bytes, sizeof(bytes), text, sizeof(text), &inst_length) == 0)
					decoded++;
			}
		}
	}

	/* The map has many thousand decodable first words with a zero tail. */
	CHECK(decoded > 10000UL);
}

/*
 * Decodes a million random byte strings of random lengths and checks what any decode satisfies.
 */
static void
test_dec_random_bytes(void)
{
	unsigned char bytes[24];
	uint32_t state;
	unsigned long iteration;
	unsigned length;
	unsigned index;

	/* Walks a fixed pseudo-random sequence so that the test is repeatable. */
	state = 0x12345678UL;
	for (iteration = 0;
	     iteration < RANDOM_CASES;
	     iteration++) {
		/* Draws the bytes, biased toward the first words of the map that decode. */
		for (index = 0;
		     index < sizeof(bytes);
		     index++) {
			state = state * 1103515245UL + 12345UL;
			bytes[index] = (unsigned char)((state >> 16) & 0xFFU);
		}
		state = state * 1103515245UL + 12345UL;
		length = (unsigned)(((state >> 16) & 0x7FFFU) % 25U);

		/* Checks the decode of the first length bytes. */
		check_invariants(bytes, length);
	}
}
