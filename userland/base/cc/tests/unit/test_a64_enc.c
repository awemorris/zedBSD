/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the arm64 encoder, the shared immediate helpers and the independent decoder.
 *
 * The expected words follow the encoding diagrams of the A64 instruction set
 * description (Arm A64 ISA release 2023-09): each row of a table of vectors
 * carries the formula that builds its word from the fixed bits of the
 * instruction and its fields, written out by hand.  The host assembler was
 * used afterwards only to compare.  The decoder of the round-trip test is
 * written from the same description by bit field, apart from the encoder's
 * table.
 *
 * Most tests assemble a line of text and compare the word and the relocation
 * of the resulting object, which tests the operand parser, the encoder and
 * the fixup hooks together.  A line is assembled with a numeric label "1:"
 * in front of it and another after it, so that "1f" is the next instruction
 * (+4 bytes) and "1b" is the instruction itself.  Other tests call the encoder with operands built
 * by hand.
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
#include "ld/ld.h"
#include "arm64/a64.h"
#include "tests/a64dec.h"

/* The longest instruction text or message any test builds. */
#define TEXT_SIZE	512

/* The size of the line the diagnostics of a failed check are formatted into. */
#define MESSAGE_SIZE	1024

/* The most words any test program assembles. */
#define WORDS_MAX	64

/*
 * One text of assembly of one instruction and the word it assembles to, with the diagram it follows.
 */
struct a64_vector {
	const char *text;
	uint32_t word;
	const char *derivation;		/* the diagram and the formula of the word */
};

/*
 * One text of assembly with its word and the one relocation it leaves.
 */
struct a64_reloc_vector {
	const char *text;
	uint32_t word;			/* the word, with the field of the symbol clear */
	uint32_t type;			/* the R_AARCH64_* number */
	int64_t addend;
	const char *symbol;
	const char *derivation;
};

/*
 * Where the assembler's messages go in the tests: a scratch file nobody reads.
 */
static FILE *diagnostic_stream;

/* The line a failed check names, kept apart so the text it quotes can be long. */
static char check_message[MESSAGE_SIZE];

/*
 * The rows of the tables of vectors, one table for each class of instruction.
 */
/*
 * The instructions of the C runtime start files, the system call stubs and the signal entry, and the rows of the worked examples.
 */
static const struct a64_vector crt_vectors[] = {
	{ "mov x29, xzr", 0xAA1F03FDU, "ORR (shifted register) 64-bit with Rm=31, Rn=31, Rd=29: 0xAA000000 | 31<<16 | 31<<5 | 29" },
	{ "mov x30, xzr", 0xAA1F03FEU, "ORR (shifted register), Rd=30: 0xAA000000 | 31<<16 | 31<<5 | 30" },
	{ "mov x19, sp", 0x910003F3U, "ADD (immediate) 64-bit, imm12=0, Rn=31 (sp), Rd=19: 0x91000000 | 31<<5 | 19" },
	{ "ldr x20, [x19]", 0xF9400274U, "LDR (immediate) unsigned offset 64-bit, imm12=0: 0xF9400000 | 19<<5 | 20" },
	{ "add x21, x19, #8", 0x91002275U, "ADD (immediate) 64-bit: 0x91000000 | 8<<10 | 19<<5 | 21" },
	{ "add x22, x21, x20, lsl #3", 0x8B140EB6U, "ADD (shifted register) 64-bit, shift lsl (00): 0x8B000000 | 20<<16 | 3<<10 | 21<<5 | 22" },
	{ "add x22, x22, #8", 0x910022D6U, "ADD (immediate) 64-bit: 0x91000000 | 8<<10 | 22<<5 | 22" },
	{ "mov x0, x20", 0xAA1403E0U, "ORR (shifted register) with Rn=31: 0xAA000000 | 20<<16 | 31<<5 | 0" },
	{ "mov x1, x21", 0xAA1503E1U, "ORR (shifted register) with Rn=31: 0xAA000000 | 21<<16 | 31<<5 | 1" },
	{ "mov x2, x22", 0xAA1603E2U, "ORR (shifted register) with Rn=31: 0xAA000000 | 22<<16 | 31<<5 | 2" },
	{ "wfe", 0xD503205FU, "HINT #2 (WFE): CRm=0, op2=2: 0xD503201F | 2<<5: 0xD503205F" },
	{ "svc #0", 0xD4000001U, "SVC imm16=0: 0xD4000001 | 0<<5" },
	{ "ret", 0xD65F03C0U, "RET with Rn=30: 0xD65F0000 | 30<<5" },
	{ "mov x8, x0", 0xAA0003E8U, "ORR (shifted register), Rm=0, Rd=8: 0xAA000000 | 0<<16 | 31<<5 | 8" },
	{ "mov x0, x1", 0xAA0103E0U, "ORR (shifted register): 0xAA000000 | 1<<16 | 31<<5 | 0" },
	{ "mov x5, x6", 0xAA0603E5U, "ORR (shifted register): 0xAA000000 | 6<<16 | 31<<5 | 5" },
	{ "stp x19, x20, [sp, #-32]!", 0xA9BE53F3U, "STP 64-bit pre-index: imm7 = -32/8: 0xA9800000 | ((-4)&0x7F)<<15 | 20<<10 | 31<<5 | 19" },
	{ "stp x29, x30, [sp, #-16]!", 0xA9BF7BFDU, "STP 64-bit pre-index: imm7 = -16/8: 0xA9800000 | ((-2)&0x7F)<<15 | 30<<10 | 31<<5 | 29" },
	{ "str x21, [sp, #16]", 0xF9000BF5U, "STR (immediate) unsigned offset 64-bit: imm12 = 16/8: 0xF9000000 | 2<<10 | 31<<5 | 21" },
	{ "ldp x19, x20, [sp], #32", 0xA8C253F3U, "LDP 64-bit post-index: imm7 = 32/8: 0xA8C00000 | 4<<15 | 20<<10 | 31<<5 | 19" },
	{ "ldp x29, x30, [sp], #16", 0xA8C17BFDU, "LDP 64-bit post-index: 0xA8C00000 | 2<<15 | 30<<10 | 31<<5 | 29" },
	{ "and x9, x21, #-16", 0x927CEEA9U, "AND (immediate) 64-bit: -16 is 60 ones rotated right by 60: N=1 immr=60 imms=59: 0x92000000 | 1<<22 | 60<<16 | 59<<10 | 21<<5 | 9" },
	{ "mov x8, #169", 0xD2801528U, "MOVZ 64-bit imm16=169: 0xD2800000 | 169<<5 | 8" },
	{ "mov w0, #0", 0x52800000U, "MOVZ 32-bit imm16=0: 0x52800000 | 0<<5 | 0" },
	{ "mov x29, #0", 0xD280001DU, "MOVZ 64-bit imm16=0: 0xD2800000 | 0<<5 | 29" },
	{ "mov x0, #127", 0xD2800FE0U, "MOVZ 64-bit: 0xD2800000 | 127<<5 | 0" },
	{ "mov x8, #1", 0xD2800028U, "MOVZ 64-bit: 0xD2800000 | 1<<5 | 8" },
	{ "blr x19", 0xD63F0260U, "BLR Rn=19: 0xD63F0000 | 19<<5" },
	{ "br x0", 0xD61F0000U, "BR Rn=0: 0xD61F0000 | 0<<5" },
	{ "mov sp, x9", 0x9100013FU, "ADD (immediate) 64-bit imm12=0, Rn=9, Rd=31 (sp): 0x91000000 | 9<<5 | 31" },
	{ "lsl x0, x1, #3", 0xD37DF020U, "UBFM 64-bit: lsl #3 is immr = -3 mod 64 = 61, imms = 63-3 = 60: 0xD3400000 | 61<<16 | 60<<10 | 1<<5 | 0" },
	{ "cset w0, eq", 0x1A9F17E0U, "CSINC 32-bit Wd, WZR, WZR, NE: cond field = EQ inverted (0001): 0x1A800400 | 31<<16 | 1<<12 | 31<<5 | 0" },
	{ "cmp x1, x2", 0xEB02003FU, "SUBS (shifted register) 64-bit, Rd=31: 0xEB000000 | 2<<16 | 1<<5 | 31" },
	{ "ldur x0, [x1, #-8]", 0xF85F8020U, "LDUR 64-bit: imm9 = -8: 0xF8400000 | ((-8)&0x1FF)<<12 | 1<<5 | 0" },
	{ "brk #0", 0xD4200000U, "BRK imm16=0: 0xD4200000 | 0<<5" },
	{ "nop", 0xD503201FU, "HINT #0 (NOP): 0xD503201F" },
	{ "ldr x1, [x0, #8]", 0xF9400401U, "LDR (immediate) unsigned offset 64-bit: imm12 = 8/8: 0xF9400000 | 1<<10 | 0<<5 | 1" },
	{ "ldr w2, [x3, #4]", 0xB9400462U, "LDR (immediate) unsigned offset 32-bit: imm12 = 4/4: 0xB9400000 | 1<<10 | 3<<5 | 2" },
	{ "str x30, [sp, #8]", 0xF90007FEU, "STR (immediate) unsigned offset 64-bit: 0xF9000000 | 1<<10 | 31<<5 | 30" },
	{ "sub sp, sp, #16", 0xD10043FFU, "SUB (immediate) 64-bit, Rn=31 Rd=31 (sp): 0xD1000000 | 16<<10 | 31<<5 | 31" },
	{ "add sp, sp, #16", 0x910043FFU, "ADD (immediate) 64-bit: 0x91000000 | 16<<10 | 31<<5 | 31" },
	{ "sub sp, sp, x15", 0xCB2F63FFU, "SUB (extended register) 64-bit, option UXTX (011), imm3=0: 0xCB206000 | 15<<16 | 31<<5 | 31" },
	{ "mrs x0, tpidr_el0", 0xD53BD040U, "MRS: op0=3 (bits 20:19), op1=3, CRn=13, CRm=0, op2=2 for TPIDR_EL0: 0xD5200000 | (3<<19 | 3<<16 | 13<<12 | 0<<8 | 2<<5) | 0" },
	{ "cbnz x0, 1f", 0xB5000020U, "CBNZ 64-bit, offset +4 (imm19=1): 0xB5000000 | 1<<5 | 0" },
	{ "b 1f", 0x14000001U, "B, offset +4 (imm26=1): 0x14000000 | 1" },
	{ "bl 1f", 0x94000001U, "BL, offset +4: 0x94000000 | 1" },
	{ "b.ne 1f", 0x54000021U, "B.cond, cond NE=0001, offset +4: 0x54000000 | 1<<5 | 1" },
	{ "adr x15, 1f", 0x1000002FU, "ADR: imm=+4 -> immlo=0, immhi=1: 0x10000000 | 0<<29 | 1<<5 | 15" },
	{ "ldrsw x3, [x15, x3, lsl #2]", 0xB8A379E3U, "LDRSW (register): option 011 (LSL), S=1: 0xB8A00000 | 3<<16 | 3<<13 | 1<<12 | 2<<10 | 15<<5 | 3" },
	{ "fmov d0, xzr", 0x9E6703E0U, "FMOV D from X: sf=1 ftype=01 rmode=00 opcode=111: 0x9E670000 | 31<<5 | 0" }
};

/*
 * ADD, SUB, ADDS, SUBS, CMP, CMN, NEG and NEGS: immediate with its shift flag, shifted register and extended register; ADC, ADCS, SBC,
 * SBCS, NGC and NGCS.
 */
static const struct a64_vector addsub_vectors[] = {
	{ "add x1, x2, #0", 0x91000041U, "ADD (immediate) 64-bit: 0x91000000 | 0<<10 | 2<<5 | 1" },
	{ "add w1, w2, #0", 0x11000041U, "ADD (immediate) 32-bit: 0x11000000 | 0<<10 | 2<<5 | 1" },
	{ "add x1, x2, #1", 0x91000441U, "ADD (immediate) 64-bit: 0x91000000 | 1<<10 | 2<<5 | 1" },
	{ "add w1, w2, #1", 0x11000441U, "ADD (immediate) 32-bit: 0x11000000 | 1<<10 | 2<<5 | 1" },
	{ "add x1, x2, #4095", 0x913FFC41U, "ADD (immediate) 64-bit: 0x91000000 | 4095<<10 | 2<<5 | 1" },
	{ "add w1, w2, #4095", 0x113FFC41U, "ADD (immediate) 32-bit: 0x11000000 | 4095<<10 | 2<<5 | 1" },
	{ "add x1, x2, #1, lsl #12", 0x91400441U, "ADD (immediate) with sh=1: 0x91000000 | 1<<22 | 1<<10 | 2<<5 | 1" },
	{ "add x1, x2, #4095, lsl #12", 0x917FFC41U, "ADD (immediate) with sh=1: 0x91000000 | 1<<22 | 4095<<10 | 2<<5 | 1" },
	{ "add x1, x2, #0, lsl #12", 0x91400041U, "ADD (immediate) with sh=1: 0x91000000 | 1<<22 | 0<<10 | 2<<5 | 1" },
	{ "add x1, x2, #4096", 0x91400441U, "ADD: 4096 is imm12=1 with sh=1: 0x91000000 | 1<<22 | 1<<10 | 2<<5 | 1" },
	{ "add x1, x2, #0xfff000", 0x917FFC41U, "ADD: 0xFFF000 is imm12=0xFFF with sh=1: 0x91000000 | 1<<22 | 0xFFF<<10 | 2<<5 | 1" },
	{ "add w1, w2, #8192", 0x11400841U, "ADD 32-bit: 8192 is imm12=2 with sh=1: 0x11000000 | 1<<22 | 2<<10 | 2<<5 | 1" },
	{ "add x1, x2, #7, lsl #0", 0x91001C41U, "ADD with lsl #0: 0x91000000 | 7<<10 | 2<<5 | 1" },
	{ "sub x1, x2, #0", 0xD1000041U, "SUB (immediate) 64-bit: 0xd1000000 | 0<<10 | 2<<5 | 1" },
	{ "sub w1, w2, #0", 0x51000041U, "SUB (immediate) 32-bit: 0x51000000 | 0<<10 | 2<<5 | 1" },
	{ "sub x1, x2, #1", 0xD1000441U, "SUB (immediate) 64-bit: 0xd1000000 | 1<<10 | 2<<5 | 1" },
	{ "sub w1, w2, #1", 0x51000441U, "SUB (immediate) 32-bit: 0x51000000 | 1<<10 | 2<<5 | 1" },
	{ "sub x1, x2, #4095", 0xD13FFC41U, "SUB (immediate) 64-bit: 0xd1000000 | 4095<<10 | 2<<5 | 1" },
	{ "sub w1, w2, #4095", 0x513FFC41U, "SUB (immediate) 32-bit: 0x51000000 | 4095<<10 | 2<<5 | 1" },
	{ "sub x1, x2, #1, lsl #12", 0xD1400441U, "SUB (immediate) with sh=1: 0xd1000000 | 1<<22 | 1<<10 | 2<<5 | 1" },
	{ "sub x1, x2, #4095, lsl #12", 0xD17FFC41U, "SUB (immediate) with sh=1: 0xd1000000 | 1<<22 | 4095<<10 | 2<<5 | 1" },
	{ "sub x1, x2, #0, lsl #12", 0xD1400041U, "SUB (immediate) with sh=1: 0xd1000000 | 1<<22 | 0<<10 | 2<<5 | 1" },
	{ "sub x1, x2, #4096", 0xD1400441U, "SUB: 4096 is imm12=1 with sh=1: 0xd1000000 | 1<<22 | 1<<10 | 2<<5 | 1" },
	{ "sub x1, x2, #0xfff000", 0xD17FFC41U, "SUB: 0xFFF000 is imm12=0xFFF with sh=1: 0xd1000000 | 1<<22 | 0xFFF<<10 | 2<<5 | 1" },
	{ "sub w1, w2, #8192", 0x51400841U, "SUB 32-bit: 8192 is imm12=2 with sh=1: 0x51000000 | 1<<22 | 2<<10 | 2<<5 | 1" },
	{ "sub x1, x2, #7, lsl #0", 0xD1001C41U, "SUB with lsl #0: 0xd1000000 | 7<<10 | 2<<5 | 1" },
	{ "add x1, x2, #-1", 0xD1000441U, "ADD of -1 is SUB of 1: 0xd1000000 | 1<<10 | 2<<5 | 1" },
	{ "add w1, w2, #-4095", 0x513FFC41U, "ADD 32-bit of -4095 is SUB of 4095: 0x51000000 | 4095<<10 | 2<<5 | 1" },
	{ "add x1, x2, #-4096", 0xD1400441U, "ADD of -4096 is SUB of 1 with sh=1: 0xd1000000 | 1<<22 | 1<<10 | 2<<5 | 1" },
	{ "add x1, x2, #-1, lsl #12", 0xD1400441U, "ADD of -1, lsl #12 is SUB of 1 with sh=1: 0xd1000000 | 1<<22 | 1<<10 | 2<<5 | 1" },
	{ "add sp, sp, #-16", 0xD10043FFU, "ADD of -16 is SUB of 16, sp: 0xd1000000 | 16<<10 | 31<<5 | 31" },
	{ "sub x1, x2, #-0xfff000", 0x917FFC41U, "SUB of -0xFFF000 is ADD of 0xFFF with sh=1: 0x91000000 | 1<<22 | 0xFFF<<10 | 2<<5 | 1" },
	{ "adds x1, x2, #-1", 0xF1000441U, "ADDS of -1 is SUBS of 1: 0xf1000000 | 1<<10 | 2<<5 | 1" },
	{ "subs w1, wsp, #-5", 0x310017E1U, "SUBS 32-bit of -5 is ADDS of 5, wsp: 0x31000000 | 5<<10 | 31<<5 | 1" },
	{ "cmp x2, #-1", 0xB100045FU, "CMP of -1 is CMN of 1: 0xb1000000 | 1<<10 | 2<<5 | 31" },
	{ "cmn w2, #-4096", 0x7140045FU, "CMN 32-bit of -4096 is CMP of 1 with sh=1: 0x71000000 | 1<<22 | 1<<10 | 2<<5 | 31" },
	{ "add x1, x2, #-0", 0x91000041U, "ADD of -0 stays ADD of 0: 0x91000000 | 0<<10 | 2<<5 | 1" },
	{ "add x3, x4, x5, lsl #7", 0x8B051C83U, "ADD (shifted register) 64-bit, shift lsl: 0x8b000000 | 0<<22 | 5<<16 | 7<<10 | 4<<5 | 3" },
	{ "add w3, w4, w5, lsl #5", 0x0B051483U, "ADD (shifted register) 32-bit, shift lsl: 0xb000000 | 0<<22 | 5<<16 | 5<<10 | 4<<5 | 3" },
	{ "add x3, x4, x5, lsr #8", 0x8B452083U, "ADD (shifted register) 64-bit, shift lsr: 0x8b000000 | 1<<22 | 5<<16 | 8<<10 | 4<<5 | 3" },
	{ "add w3, w4, w5, lsr #6", 0x0B451883U, "ADD (shifted register) 32-bit, shift lsr: 0xb000000 | 1<<22 | 5<<16 | 6<<10 | 4<<5 | 3" },
	{ "add x3, x4, x5, asr #9", 0x8B852483U, "ADD (shifted register) 64-bit, shift asr: 0x8b000000 | 2<<22 | 5<<16 | 9<<10 | 4<<5 | 3" },
	{ "add w3, w4, w5, asr #7", 0x0B851C83U, "ADD (shifted register) 32-bit, shift asr: 0xb000000 | 2<<22 | 5<<16 | 7<<10 | 4<<5 | 3" },
	{ "add x3, x4, x5", 0x8B050083U, "ADD (shifted register) no shift: 0x8b000000 | 5<<16 | 4<<5 | 3" },
	{ "add x0, xzr, x5", 0x8B0503E0U, "ADD (shifted register) with Rn=31 (xzr): 0x8b000000 | 5<<16 | 31<<5 | 0" },
	{ "add x0, sp, x2", 0x8B2263E0U, "ADD (extended register) UXTX with Rn=31 (sp): 0x8b206000 | 2<<16 | 31<<5 | 0" },
	{ "add sp, x1, x2", 0x8B22603FU, "ADD (extended register) UXTX with Rd=31 (sp): 0x8b206000 | 2<<16 | 1<<5 | 31" },
	{ "sub x3, x4, x5, lsl #7", 0xCB051C83U, "SUB (shifted register) 64-bit, shift lsl: 0xcb000000 | 0<<22 | 5<<16 | 7<<10 | 4<<5 | 3" },
	{ "sub w3, w4, w5, lsl #5", 0x4B051483U, "SUB (shifted register) 32-bit, shift lsl: 0x4b000000 | 0<<22 | 5<<16 | 5<<10 | 4<<5 | 3" },
	{ "sub x3, x4, x5, lsr #8", 0xCB452083U, "SUB (shifted register) 64-bit, shift lsr: 0xcb000000 | 1<<22 | 5<<16 | 8<<10 | 4<<5 | 3" },
	{ "sub w3, w4, w5, lsr #6", 0x4B451883U, "SUB (shifted register) 32-bit, shift lsr: 0x4b000000 | 1<<22 | 5<<16 | 6<<10 | 4<<5 | 3" },
	{ "sub x3, x4, x5, asr #9", 0xCB852483U, "SUB (shifted register) 64-bit, shift asr: 0xcb000000 | 2<<22 | 5<<16 | 9<<10 | 4<<5 | 3" },
	{ "sub w3, w4, w5, asr #7", 0x4B851C83U, "SUB (shifted register) 32-bit, shift asr: 0x4b000000 | 2<<22 | 5<<16 | 7<<10 | 4<<5 | 3" },
	{ "sub x3, x4, x5", 0xCB050083U, "SUB (shifted register) no shift: 0xcb000000 | 5<<16 | 4<<5 | 3" },
	{ "sub x0, xzr, x5", 0xCB0503E0U, "SUB (shifted register) with Rn=31 (xzr): 0xcb000000 | 5<<16 | 31<<5 | 0" },
	{ "sub x0, sp, x2", 0xCB2263E0U, "SUB (extended register) UXTX with Rn=31 (sp): 0xcb206000 | 2<<16 | 31<<5 | 0" },
	{ "sub sp, x1, x2", 0xCB22603FU, "SUB (extended register) UXTX with Rd=31 (sp): 0xcb206000 | 2<<16 | 1<<5 | 31" },
	{ "cmp x1, #0", 0xF100003FU, "SUBS (immediate) 64-bit, Rd=31: 0xF1000000 | 0<<10 | 1<<5 | 31" },
	{ "cmp w1, #0", 0x7100003FU, "SUBS (immediate) 32-bit, Rd=31: 0x71000000 | 0<<10 | 1<<5 | 31" },
	{ "cmn x1, #0", 0xB100003FU, "ADDS (immediate) 64-bit, Rd=31: 0xB1000000 | 0<<10 | 1<<5 | 31" },
	{ "cmn w1, #0", 0x3100003FU, "ADDS (immediate) 32-bit, Rd=31: 0x31000000 | 0<<10 | 1<<5 | 31" },
	{ "cmp x1, #1", 0xF100043FU, "SUBS (immediate) 64-bit, Rd=31: 0xF1000000 | 1<<10 | 1<<5 | 31" },
	{ "cmp w1, #1", 0x7100043FU, "SUBS (immediate) 32-bit, Rd=31: 0x71000000 | 1<<10 | 1<<5 | 31" },
	{ "cmn x1, #1", 0xB100043FU, "ADDS (immediate) 64-bit, Rd=31: 0xB1000000 | 1<<10 | 1<<5 | 31" },
	{ "cmn w1, #1", 0x3100043FU, "ADDS (immediate) 32-bit, Rd=31: 0x31000000 | 1<<10 | 1<<5 | 31" },
	{ "cmp x1, #4095", 0xF13FFC3FU, "SUBS (immediate) 64-bit, Rd=31: 0xF1000000 | 4095<<10 | 1<<5 | 31" },
	{ "cmp w1, #4095", 0x713FFC3FU, "SUBS (immediate) 32-bit, Rd=31: 0x71000000 | 4095<<10 | 1<<5 | 31" },
	{ "cmn x1, #4095", 0xB13FFC3FU, "ADDS (immediate) 64-bit, Rd=31: 0xB1000000 | 4095<<10 | 1<<5 | 31" },
	{ "cmn w1, #4095", 0x313FFC3FU, "ADDS (immediate) 32-bit, Rd=31: 0x31000000 | 4095<<10 | 1<<5 | 31" },
	{ "cmp sp, #16", 0xF10043FFU, "SUBS (immediate): Rn=31 is sp: 0xF1000000 | 16<<10 | 31<<5 | 31" },
	{ "cmp x1, #1, lsl #12", 0xF140043FU, "SUBS (immediate) sh=1: 0xF1000000 | 1<<22 | 1<<10 | 1<<5 | 31" },
	{ "cmp x1, x2", 0xEB02003FU, "SUBS (shifted register) 64-bit, Rd=31: 0xEB000000 | 2<<16 | 1<<5 | 31" },
	{ "cmp w1, w2", 0x6B02003FU, "SUBS (shifted register) 32-bit: 0x6B000000 | 2<<16 | 1<<5 | 31" },
	{ "cmp x1, x2, lsl #4", 0xEB02103FU, "SUBS (shifted register), shift lsl 4: 0xEB000000 | 2<<16 | 4<<10 | 1<<5 | 31" },
	{ "cmn x1, x2", 0xAB02003FU, "ADDS (shifted register) 64-bit, Rd=31: 0xAB000000 | 2<<16 | 1<<5 | 31" },
	{ "cmn w1, w2, asr #3", 0x2B820C3FU, "ADDS (shifted register) 32-bit, shift asr 3: 0x2B000000 | 2<<22 | 2<<16 | 3<<10 | 1<<5 | 31" },
	{ "neg x1, x2", 0xCB0203E1U, "SUB (shifted register) with Rn=31: 0xCB000000 | 2<<16 | 31<<5 | 1" },
	{ "neg w1, w2, lsl #2", 0x4B020BE1U, "SUB (shifted register) 32-bit with Rn=31, lsl 2: 0x4B000000 | 2<<16 | 2<<10 | 31<<5 | 1" },
	{ "subs x10, x10, #64", 0xF101014AU, "SUBS (immediate) 64-bit: 0xF1000000 | 64<<10 | 10<<5 | 10" },
	{ "subs w1, w2, #1, lsl #12", 0x71400441U, "SUBS (immediate) 32-bit, sh=1: 0x71000000 | 1<<22 | 1<<10 | 2<<5 | 1" },
	{ "adds x1, sp, #4095", 0xB13FFFE1U, "ADDS (immediate) 64-bit, Rn=31 (sp): 0xB1000000 | 4095<<10 | 31<<5 | 1" },
	{ "adds w1, w2, #8", 0x31002041U, "ADDS (immediate) 32-bit: 0x31000000 | 8<<10 | 2<<5 | 1" },
	{ "adds x1, x2, x3", 0xAB030041U, "ADDS (shifted register) 64-bit: 0xAB000000 | 3<<16 | 2<<5 | 1" },
	{ "subs w1, w2, w3, asr #31", 0x6B837C41U, "SUBS (shifted register) 32-bit, shift asr 31: 0x6B000000 | 2<<22 | 3<<16 | 31<<10 | 2<<5 | 1" },
	{ "subs x1, x2, x3, lsr #63", 0xEB43FC41U, "SUBS (shifted register) 64-bit, shift lsr 63: 0xEB000000 | 1<<22 | 3<<16 | 63<<10 | 2<<5 | 1" },
	{ "adds x1, sp, x3", 0xAB2363E1U, "ADDS (extended register) 64-bit, option UXTX: 0xAB200000 | 3<<16 | 3<<13 | 31<<5 | 1" },
	{ "subs x1, sp, x3, lsl #4", 0xEB2373E1U, "SUBS (extended register), option UXTX, imm3=4: 0xEB200000 | 3<<16 | 3<<13 | 4<<10 | 31<<5 | 1" },
	{ "adds x1, x2, w3, sxtw #2", 0xAB23C841U, "ADDS (extended register), option SXTW, imm3=2: 0xAB200000 | 3<<16 | 6<<13 | 2<<10 | 2<<5 | 1" },
	{ "subs w1, wsp, w3", 0x6B2343E1U, "SUBS (extended register) 32-bit, option UXTW: 0x6B200000 | 3<<16 | 2<<13 | 31<<5 | 1" },
	{ "add x1, x2, w3, uxtb", 0x8B230041U, "ADD (extended register), option UXTB: 0x8B200000 | 3<<16 | 0<<13 | 2<<5 | 1" },
	{ "add x1, x2, x3, sxtx #3", 0x8B23EC41U, "ADD (extended register), option SXTX, imm3=3: 0x8B200000 | 3<<16 | 7<<13 | 3<<10 | 2<<5 | 1" },
	{ "sub sp, sp, w3, uxth #1", 0xCB2327FFU, "SUB (extended register), option UXTH, imm3=1: 0xCB200000 | 3<<16 | 1<<13 | 1<<10 | 31<<5 | 31" },
	{ "add wsp, w2, w3, lsl #2", 0x0B23485FU, "ADD (extended register) 32-bit, option UXTW, imm3=2: 0x0B200000 | 3<<16 | 2<<13 | 2<<10 | 2<<5 | 31" },
	{ "add w1, w2, w3, sxtb", 0x0B238041U, "ADD (extended register) 32-bit, option SXTB: 0x0B200000 | 3<<16 | 4<<13 | 2<<5 | 1" },
	{ "cmp sp, x2", 0xEB2263FFU, "SUBS (extended register), option UXTX, Rd=31: 0xEB200000 | 2<<16 | 3<<13 | 31<<5 | 31" },
	{ "cmp x1, w2, uxtb #2", 0xEB22083FU, "SUBS (extended register), option UXTB, imm3=2, Rd=31: 0xEB200000 | 2<<16 | 0<<13 | 2<<10 | 1<<5 | 31" },
	{ "cmn wsp, w2, lsl #1", 0x2B2247FFU, "ADDS (extended register) 32-bit, option UXTW, imm3=1, Rd=31: 0x2B200000 | 2<<16 | 2<<13 | 1<<10 | 31<<5 | 31" },
	{ "cmn x1, w2, sxth", 0xAB22A03FU, "ADDS (extended register), option SXTH, Rd=31: 0xAB200000 | 2<<16 | 5<<13 | 1<<5 | 31" },
	{ "negs x1, x2", 0xEB0203E1U, "SUBS (shifted register) with Rn=31: 0xEB000000 | 2<<16 | 31<<5 | 1" },
	{ "negs w1, w2, lsl #3", 0x6B020FE1U, "SUBS (shifted register) 32-bit with Rn=31, lsl 3: 0x6B000000 | 2<<16 | 3<<10 | 31<<5 | 1" },
	{ "adc x1, x2, x3", 0x9A030041U, "ADC 64-bit: 0x9A000000 | 3<<16 | 2<<5 | 1" },
	{ "adc w1, w2, w3", 0x1A030041U, "ADC 32-bit: 0x1A000000 | 3<<16 | 2<<5 | 1" },
	{ "adcs x1, x2, x3", 0xBA030041U, "ADCS 64-bit: 0xBA000000 | 3<<16 | 2<<5 | 1" },
	{ "adcs w1, w2, wzr", 0x3A1F0041U, "ADCS 32-bit, Rm=31: 0x3A000000 | 31<<16 | 2<<5 | 1" },
	{ "sbc x1, x2, x3", 0xDA030041U, "SBC 64-bit: 0xDA000000 | 3<<16 | 2<<5 | 1" },
	{ "sbc w1, w2, w3", 0x5A030041U, "SBC 32-bit: 0x5A000000 | 3<<16 | 2<<5 | 1" },
	{ "sbcs x1, x2, x3", 0xFA030041U, "SBCS 64-bit: 0xFA000000 | 3<<16 | 2<<5 | 1" },
	{ "sbcs w1, w2, w3", 0x7A030041U, "SBCS 32-bit: 0x7A000000 | 3<<16 | 2<<5 | 1" },
	{ "ngc x1, x3", 0xDA0303E1U, "SBC 64-bit with Rn=31: 0xDA000000 | 3<<16 | 31<<5 | 1" },
	{ "ngc w1, w3", 0x5A0303E1U, "SBC 32-bit with Rn=31: 0x5A000000 | 3<<16 | 31<<5 | 1" },
	{ "ngcs x1, x3", 0xFA0303E1U, "SBCS 64-bit with Rn=31: 0xFA000000 | 3<<16 | 31<<5 | 1" },
	{ "ngcs w1, w3", 0x7A0303E1U, "SBCS 32-bit with Rn=31: 0x7A000000 | 3<<16 | 31<<5 | 1" }
};

/*
 * AND, ORR, EOR and TST with a bitmask immediate: each value written as a run of ones, rotated and replicated.
 */
static const struct a64_vector logimm_vectors[] = {
	{ "and x1, x2, #0xff", 0x92401C41U, "AND 64-bit: element 64, 8 ones, rotation 0: N=1 immr=0 imms=8-1: 0x92000000 | 1<<22 | 0<<16 | 7<<10 | 2<<5 | 1" },
	{ "orr x1, x2, #0xffff", 0xB2403C41U, "ORR 64-bit: 16 ones: imms=15: 0xb2000000 | 1<<22 | 0<<16 | 15<<10 | 2<<5 | 1" },
	{ "eor x1, x2, #0xffffffff", 0xD2407C41U, "EOR 64-bit: 32 ones: imms=31: 0xd2000000 | 1<<22 | 0<<16 | 31<<10 | 2<<5 | 1" },
	{ "and x1, x2, #-16", 0x927CEC41U, "AND 64-bit: 60 ones rotated right by 60: immr=60 imms=59: 0x92000000 | 1<<22 | 60<<16 | 59<<10 | 2<<5 | 1" },
	{ "and x1, x2, #0xfffffffffffffffe", 0x927FF841U, "AND 64-bit: 63 ones rotated right by 63: 0x92000000 | 1<<22 | 63<<16 | 62<<10 | 2<<5 | 1" },
	{ "orr x1, x2, #0x7fffffffffffffff", 0xB240F841U, "ORR 64-bit: 63 ones: 0xb2000000 | 1<<22 | 0<<16 | 62<<10 | 2<<5 | 1" },
	{ "orr x1, x2, #0x8000000000000000", 0xB2410041U, "ORR 64-bit: one 1 rotated right by 1: 0xb2000000 | 1<<22 | 1<<16 | 0<<10 | 2<<5 | 1" },
	{ "orr x1, x2, #0x5555555555555555", 0xB200F041U, "ORR 64-bit: element 2 (imms=0b11110x, x=0), one 1, rotation 0: 0xb2000000 | 0<<22 | 0<<16 | 60<<10 | 2<<5 | 1" },
	{ "orr x1, x2, #0xaaaaaaaaaaaaaaaa", 0xB201F041U, "ORR 64-bit: element 2, 0b10 is 0b01 rotated right by 1: 0xb2000000 | 0<<22 | 1<<16 | 60<<10 | 2<<5 | 1" },
	{ "and x1, x2, #0x3333333333333333", 0x9200E441U, "AND 64-bit: element 4 (imms=0b1110xx), two ones: imms=0b111001: 0x92000000 | 0<<22 | 0<<16 | 57<<10 | 2<<5 | 1" },
	{ "and x1, x2, #0x1111111111111111", 0x9200E041U, "AND 64-bit: element 4, one 1: imms=0b111000: 0x92000000 | 0<<22 | 0<<16 | 56<<10 | 2<<5 | 1" },
	{ "and x1, x2, #0x6666666666666666", 0x9203E441U, "AND 64-bit: element 4, 0110 is 0011 rotated right by 3: 0x92000000 | 0<<22 | 3<<16 | 57<<10 | 2<<5 | 1" },
	{ "eor x1, x2, #0x0f0f0f0f0f0f0f0f", 0xD200CC41U, "EOR 64-bit: element 8 (imms=0b110xxx), four ones: imms=0b110011: 0xd2000000 | 0<<22 | 0<<16 | 51<<10 | 2<<5 | 1" },
	{ "eor x1, x2, #0xf0f0f0f0f0f0f0f0", 0xD204CC41U, "EOR 64-bit: element 8, 0xF0 is 0x0F rotated right by 4: 0xd2000000 | 0<<22 | 4<<16 | 51<<10 | 2<<5 | 1" },
	{ "and x1, x2, #0x00ff00ff00ff00ff", 0x92009C41U, "AND 64-bit: element 16 (imms=0b10xxxx), eight ones: imms=0b100111: 0x92000000 | 0<<22 | 0<<16 | 39<<10 | 2<<5 | 1" },
	{ "and x1, x2, #0xff00ff00ff00ff00", 0x92089C41U, "AND 64-bit: element 16, 0xFF00 is 0x00FF rotated right by 8: 0x92000000 | 0<<22 | 8<<16 | 39<<10 | 2<<5 | 1" },
	{ "and x1, x2, #0x0000ffff0000ffff", 0x92003C41U, "AND 64-bit: element 32 (imms=0b0xxxxx), sixteen ones: imms=0b001111: 0x92000000 | 0<<22 | 0<<16 | 15<<10 | 2<<5 | 1" },
	{ "and w1, w2, #0xff", 0x12001C41U, "AND 32-bit: element 32 (imms=0b0xxxxx), eight ones: imms=7: 0x12000000 | 0<<22 | 0<<16 | 7<<10 | 2<<5 | 1" },
	{ "orr w1, w2, #0x7fffffff", 0x32007841U, "ORR 32-bit: 31 ones: imms=30: 0x32000000 | 0<<22 | 0<<16 | 30<<10 | 2<<5 | 1" },
	{ "orr w1, w2, #0x80000000", 0x32010041U, "ORR 32-bit: one 1 rotated right by 1: 0x32000000 | 0<<22 | 1<<16 | 0<<10 | 2<<5 | 1" },
	{ "eor w1, w2, #0xfffffffe", 0x521F7841U, "EOR 32-bit: 31 ones rotated right by 31: 0x52000000 | 0<<22 | 31<<16 | 30<<10 | 2<<5 | 1" },
	{ "and w1, w2, #0x55555555", 0x1200F041U, "AND 32-bit: element 2, one 1: 0x12000000 | 0<<22 | 0<<16 | 60<<10 | 2<<5 | 1" },
	{ "and w1, w2, #0xff00ff00", 0x12089C41U, "AND 32-bit: element 16, 0xFF00 is 0x00FF rotated right by 8: 0x12000000 | 0<<22 | 8<<16 | 39<<10 | 2<<5 | 1" },
	{ "orr w1, w2, #0xf0f0f0f0", 0x3204CC41U, "ORR 32-bit: element 8, 0xF0 is 0x0F rotated right by 4: 0x32000000 | 0<<22 | 4<<16 | 51<<10 | 2<<5 | 1" },
	{ "orr sp, x2, #0xff", 0xB2401C5FU, "ORR (immediate): Rd=31 is sp: 0xb2000000 | 1<<22 | 0<<16 | 7<<10 | 2<<5 | 31" },
	{ "and x0, xzr, #0xff", 0x92401FE0U, "AND (immediate): Rn=31 is the zero register: 0x92000000 | 1<<22 | 0<<16 | 7<<10 | 31<<5 | 0" },
	{ "tst x1, #0xff", 0xF2401C3FU, "ANDS (immediate) 64-bit with Rd=31: 0xF2000000 | 1<<22 | 0<<16 | 7<<10 | 1<<5 | 31" },
	{ "tst w1, #0xff", 0x72001C3FU, "ANDS (immediate) 32-bit with Rd=31: 0x72000000 | 0<<22 | 0<<16 | 7<<10 | 1<<5 | 31" },
	{ "tst x3, #0x8000000000000000", 0xF241007FU, "ANDS (immediate): one 1 rotated right by 1: 0xF2000000 | 1<<22 | 1<<16 | 0<<10 | 3<<5 | 31" },
	{ "bic x1, x2, #0xffffffffffffff00", 0x92401C41U, "BIC of a value is AND of its complement 0xff: 0x92000000 | 1<<22 | 0<<16 | 7<<10 | 2<<5 | 1" },
	{ "bic w1, w2, #1", 0x121F7841U, "BIC 32-bit: AND of 0xfffffffe: 0x12000000 | 0<<22 | 31<<16 | 30<<10 | 2<<5 | 1" },
	{ "bic w1, w2, #-256", 0x12001C41U, "BIC 32-bit of -256: AND of 0xff: 0x12000000 | 0<<22 | 0<<16 | 7<<10 | 2<<5 | 1" },
	{ "bic sp, x2, #1", 0x927FF85FU, "BIC to sp: AND of 0xfffffffffffffffe: 0x92000000 | 1<<22 | 63<<16 | 62<<10 | 2<<5 | 31" },
	{ "bics x1, x2, #1", 0xF27FF841U, "BICS: ANDS of 0xfffffffffffffffe: 0xF2000000 | 1<<22 | 63<<16 | 62<<10 | 2<<5 | 1" },
	{ "orn w1, w2, #0xff", 0x32185C41U, "ORN 32-bit: ORR of 0xffffff00: 0x32000000 | 0<<22 | 24<<16 | 23<<10 | 2<<5 | 1" },
	{ "eon x1, x2, #0x5555555555555555", 0xD201F041U, "EON: EOR of 0xaaaaaaaaaaaaaaaa: 0xd2000000 | 0<<22 | 1<<16 | 60<<10 | 2<<5 | 1" }
};

/*
 * AND, ORR, EOR, MVN, TST and MOV of shifted registers, and MUL, SDIV and UDIV; ANDS, BIC, BICS, ORN and EON.
 */
static const struct a64_vector logreg_vectors[] = {
	{ "and x1, x2, x3", 0x8A030041U, "AND (shifted register) 64-bit: 0x8a000000 | 3<<16 | 2<<5 | 1" },
	{ "and w1, w2, w3", 0x0A030041U, "AND (shifted register) 32-bit: 0xa000000 | 3<<16 | 2<<5 | 1" },
	{ "and x1, x2, x3, lsl #9", 0x8A032441U, "AND (shifted register) shift lsl: 0x8a000000 | 0<<22 | 3<<16 | 9<<10 | 2<<5 | 1" },
	{ "and x1, x2, x3, lsr #10", 0x8A432841U, "AND (shifted register) shift lsr: 0x8a000000 | 1<<22 | 3<<16 | 10<<10 | 2<<5 | 1" },
	{ "and x1, x2, x3, asr #11", 0x8A832C41U, "AND (shifted register) shift asr: 0x8a000000 | 2<<22 | 3<<16 | 11<<10 | 2<<5 | 1" },
	{ "and x1, xzr, x3", 0x8A0303E1U, "AND (shifted register) with Rn=31: 0x8a000000 | 3<<16 | 31<<5 | 1" },
	{ "orr x1, x2, x3", 0xAA030041U, "ORR (shifted register) 64-bit: 0xaa000000 | 3<<16 | 2<<5 | 1" },
	{ "orr w1, w2, w3", 0x2A030041U, "ORR (shifted register) 32-bit: 0x2a000000 | 3<<16 | 2<<5 | 1" },
	{ "orr x1, x2, x3, lsl #9", 0xAA032441U, "ORR (shifted register) shift lsl: 0xaa000000 | 0<<22 | 3<<16 | 9<<10 | 2<<5 | 1" },
	{ "orr x1, x2, x3, lsr #10", 0xAA432841U, "ORR (shifted register) shift lsr: 0xaa000000 | 1<<22 | 3<<16 | 10<<10 | 2<<5 | 1" },
	{ "orr x1, x2, x3, asr #11", 0xAA832C41U, "ORR (shifted register) shift asr: 0xaa000000 | 2<<22 | 3<<16 | 11<<10 | 2<<5 | 1" },
	{ "orr x1, xzr, x3", 0xAA0303E1U, "ORR (shifted register) with Rn=31: 0xaa000000 | 3<<16 | 31<<5 | 1" },
	{ "eor x1, x2, x3", 0xCA030041U, "EOR (shifted register) 64-bit: 0xca000000 | 3<<16 | 2<<5 | 1" },
	{ "eor w1, w2, w3", 0x4A030041U, "EOR (shifted register) 32-bit: 0x4a000000 | 3<<16 | 2<<5 | 1" },
	{ "eor x1, x2, x3, lsl #9", 0xCA032441U, "EOR (shifted register) shift lsl: 0xca000000 | 0<<22 | 3<<16 | 9<<10 | 2<<5 | 1" },
	{ "eor x1, x2, x3, lsr #10", 0xCA432841U, "EOR (shifted register) shift lsr: 0xca000000 | 1<<22 | 3<<16 | 10<<10 | 2<<5 | 1" },
	{ "eor x1, x2, x3, asr #11", 0xCA832C41U, "EOR (shifted register) shift asr: 0xca000000 | 2<<22 | 3<<16 | 11<<10 | 2<<5 | 1" },
	{ "eor x1, xzr, x3", 0xCA0303E1U, "EOR (shifted register) with Rn=31: 0xca000000 | 3<<16 | 31<<5 | 1" },
	{ "mvn x1, x2", 0xAA2203E1U, "ORN (shifted register) 64-bit with Rn=31: 0xAA200000 | 2<<16 | 31<<5 | 1" },
	{ "mvn w1, w2", 0x2A2203E1U, "ORN (shifted register) 32-bit with Rn=31: 0x2A200000 | 2<<16 | 31<<5 | 1" },
	{ "mvn x1, x2, lsr #5", 0xAA6217E1U, "ORN (shifted register), lsr 5: 0xAA200000 | 1<<22 | 2<<16 | 5<<10 | 31<<5 | 1" },
	{ "tst x1, x2", 0xEA02003FU, "ANDS (shifted register) 64-bit with Rd=31: 0xEA000000 | 2<<16 | 1<<5 | 31" },
	{ "tst w1, w2, lsl #3", 0x6A020C3FU, "ANDS (shifted register) 32-bit, lsl 3: 0x6A000000 | 2<<16 | 3<<10 | 1<<5 | 31" },
	{ "mov x0, x7", 0xAA0703E0U, "ORR (shifted register) with Rn=31, Rm=7: 0xAA000000 | 7<<16 | 31<<5 | 0" },
	{ "mov w0, w7", 0x2A0703E0U, "ORR (shifted register) 32-bit: 0x2A000000 | 7<<16 | 31<<5 | 0" },
	{ "mov x5, x12", 0xAA0C03E5U, "ORR (shifted register) with Rn=31, Rm=12: 0xAA000000 | 12<<16 | 31<<5 | 5" },
	{ "mov w5, w12", 0x2A0C03E5U, "ORR (shifted register) 32-bit: 0x2A000000 | 12<<16 | 31<<5 | 5" },
	{ "mov x17, x24", 0xAA1803F1U, "ORR (shifted register) with Rn=31, Rm=24: 0xAA000000 | 24<<16 | 31<<5 | 17" },
	{ "mov w17, w24", 0x2A1803F1U, "ORR (shifted register) 32-bit: 0x2A000000 | 24<<16 | 31<<5 | 17" },
	{ "mov x28, x4", 0xAA0403FCU, "ORR (shifted register) with Rn=31, Rm=4: 0xAA000000 | 4<<16 | 31<<5 | 28" },
	{ "mov w28, w4", 0x2A0403FCU, "ORR (shifted register) 32-bit: 0x2A000000 | 4<<16 | 31<<5 | 28" },
	{ "mov x29, x5", 0xAA0503FDU, "ORR (shifted register) with Rn=31, Rm=5: 0xAA000000 | 5<<16 | 31<<5 | 29" },
	{ "mov w29, w5", 0x2A0503FDU, "ORR (shifted register) 32-bit: 0x2A000000 | 5<<16 | 31<<5 | 29" },
	{ "mov x30, x6", 0xAA0603FEU, "ORR (shifted register) with Rn=31, Rm=6: 0xAA000000 | 6<<16 | 31<<5 | 30" },
	{ "mov w30, w6", 0x2A0603FEU, "ORR (shifted register) 32-bit: 0x2A000000 | 6<<16 | 31<<5 | 30" },
	{ "mov x0, xzr", 0xAA1F03E0U, "ORR (shifted register) with Rm=31: 0xAA000000 | 31<<16 | 31<<5 | 0" },
	{ "mov wsp, w1", 0x1100003FU, "ADD (immediate) 32-bit imm12=0 with Rd=31 (wsp): 0x11000000 | 1<<5 | 31" },
	{ "mov x0, sp", 0x910003E0U, "ADD (immediate) 64-bit imm12=0, Rn=31 (sp): 0x91000000 | 31<<5 | 0" },
	{ "mov sp, sp", 0x910003FFU, "ADD (immediate) imm12=0 on sp: 0x91000000 | 31<<5 | 31" },
	{ "mul x1, x2, x3", 0x9B037C41U, "MADD 64-bit with Ra=31: 0x9B000000 | 3<<16 | 31<<10 | 2<<5 | 1" },
	{ "mul w1, w2, w3", 0x1B037C41U, "MADD 32-bit with Ra=31: 0x1B000000 | 3<<16 | 31<<10 | 2<<5 | 1" },
	{ "sdiv x1, x2, x3", 0x9AC30C41U, "SDIV 64-bit: 0x9AC00C00 | 3<<16 | 2<<5 | 1" },
	{ "sdiv w1, w2, w3", 0x1AC30C41U, "SDIV 32-bit: 0x1AC00C00 | 3<<16 | 2<<5 | 1" },
	{ "udiv x1, x2, x3", 0x9AC30841U, "UDIV 64-bit: 0x9AC00800 | 3<<16 | 2<<5 | 1" },
	{ "udiv w1, w2, w3", 0x1AC30841U, "UDIV 32-bit: 0x1AC00800 | 3<<16 | 2<<5 | 1" },
	{ "ands x1, x2, #0xff", 0xF2401C41U, "ANDS (immediate) 64-bit, N=1 immr=0 imms=7: 0xF2000000 | 1<<22 | 0<<16 | 7<<10 | 2<<5 | 1" },
	{ "ands w1, w2, #0x1", 0x72000041U, "ANDS (immediate) 32-bit, immr=0 imms=0: 0x72000000 | 0<<16 | 0<<10 | 2<<5 | 1" },
	{ "ands x1, x2, x3", 0xEA030041U, "ANDS (shifted register) 64-bit: 0xEA000000 | 3<<16 | 2<<5 | 1" },
	{ "ands w1, w2, w3, ror #7", 0x6AC31C41U, "ANDS (shifted register) 32-bit, shift ror 7: 0x6A000000 | 3<<22 | 3<<16 | 7<<10 | 2<<5 | 1" },
	{ "tst x1, x2, ror #63", 0xEAC2FC3FU, "ANDS (shifted register), shift ror 63, Rd=31: 0xEA000000 | 3<<22 | 2<<16 | 63<<10 | 1<<5 | 31" },
	{ "and x1, x2, x3, ror #1", 0x8AC30441U, "AND (shifted register), shift ror 1: 0x8A000000 | 3<<22 | 3<<16 | 1<<10 | 2<<5 | 1" },
	{ "bic x1, x2, x3", 0x8A230041U, "BIC (shifted register) 64-bit: N=1: 0x8A200000 | 3<<16 | 2<<5 | 1" },
	{ "bic w1, w2, w3, lsl #4", 0x0A231041U, "BIC (shifted register) 32-bit, lsl 4: 0x0A200000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "bics x1, x2, x3, asr #2", 0xEAA30841U, "BICS (shifted register) 64-bit, asr 2: 0xEA200000 | 2<<22 | 3<<16 | 2<<10 | 2<<5 | 1" },
	{ "bics w1, w2, w3", 0x6A230041U, "BICS (shifted register) 32-bit: 0x6A200000 | 3<<16 | 2<<5 | 1" },
	{ "orn x1, x2, x3, lsr #5", 0xAA631441U, "ORN (shifted register) 64-bit, lsr 5: 0xAA200000 | 1<<22 | 3<<16 | 5<<10 | 2<<5 | 1" },
	{ "orn w1, w2, w3", 0x2A230041U, "ORN (shifted register) 32-bit: 0x2A200000 | 3<<16 | 2<<5 | 1" },
	{ "eon x1, x2, x3", 0xCA230041U, "EON (shifted register) 64-bit: 0xCA200000 | 3<<16 | 2<<5 | 1" },
	{ "eon w1, w2, w3, ror #31", 0x4AE37C41U, "EON (shifted register) 32-bit, ror 31: 0x4A200000 | 3<<22 | 3<<16 | 31<<10 | 2<<5 | 1" }
};

/*
 * MOVZ, MOVK and MOVN, and the mov of an immediate that becomes one of them or an ORR from the zero register.
 */
static const struct a64_vector movimm_vectors[] = {
	{ "movz x1, #0x1234, lsl #0", 0xD2824681U, "MOVZ 64-bit hw=0: 0xD2800000 | 0<<21 | 0x1234<<5 | 1" },
	{ "movk x1, #0xabcd, lsl #0", 0xF29579A1U, "MOVK 64-bit hw=0: 0xF2800000 | 0<<21 | 0xABCD<<5 | 1" },
	{ "movn x1, #0x0f0f, lsl #0", 0x9281E1E1U, "MOVN 64-bit hw=0: 0x92800000 | 0<<21 | 0x0F0F<<5 | 1" },
	{ "movz x1, #0x1234, lsl #16", 0xD2A24681U, "MOVZ 64-bit hw=1: 0xD2800000 | 1<<21 | 0x1234<<5 | 1" },
	{ "movk x1, #0xabcd, lsl #16", 0xF2B579A1U, "MOVK 64-bit hw=1: 0xF2800000 | 1<<21 | 0xABCD<<5 | 1" },
	{ "movn x1, #0x0f0f, lsl #16", 0x92A1E1E1U, "MOVN 64-bit hw=1: 0x92800000 | 1<<21 | 0x0F0F<<5 | 1" },
	{ "movz x1, #0x1234, lsl #32", 0xD2C24681U, "MOVZ 64-bit hw=2: 0xD2800000 | 2<<21 | 0x1234<<5 | 1" },
	{ "movk x1, #0xabcd, lsl #32", 0xF2D579A1U, "MOVK 64-bit hw=2: 0xF2800000 | 2<<21 | 0xABCD<<5 | 1" },
	{ "movn x1, #0x0f0f, lsl #32", 0x92C1E1E1U, "MOVN 64-bit hw=2: 0x92800000 | 2<<21 | 0x0F0F<<5 | 1" },
	{ "movz x1, #0x1234, lsl #48", 0xD2E24681U, "MOVZ 64-bit hw=3: 0xD2800000 | 3<<21 | 0x1234<<5 | 1" },
	{ "movk x1, #0xabcd, lsl #48", 0xF2F579A1U, "MOVK 64-bit hw=3: 0xF2800000 | 3<<21 | 0xABCD<<5 | 1" },
	{ "movn x1, #0x0f0f, lsl #48", 0x92E1E1E1U, "MOVN 64-bit hw=3: 0x92800000 | 3<<21 | 0x0F0F<<5 | 1" },
	{ "movz w1, #0x1234, lsl #0", 0x52824681U, "MOVZ 32-bit hw=0: 0x52800000 | 0<<21 | 0x1234<<5 | 1" },
	{ "movk w1, #0xabcd, lsl #0", 0x729579A1U, "MOVK 32-bit hw=0: 0x72800000 | 0<<21 | 0xABCD<<5 | 1" },
	{ "movn w1, #0x0f0f, lsl #0", 0x1281E1E1U, "MOVN 32-bit hw=0: 0x12800000 | 0<<21 | 0x0F0F<<5 | 1" },
	{ "movz w1, #0x1234, lsl #16", 0x52A24681U, "MOVZ 32-bit hw=1: 0x52800000 | 1<<21 | 0x1234<<5 | 1" },
	{ "movk w1, #0xabcd, lsl #16", 0x72B579A1U, "MOVK 32-bit hw=1: 0x72800000 | 1<<21 | 0xABCD<<5 | 1" },
	{ "movn w1, #0x0f0f, lsl #16", 0x12A1E1E1U, "MOVN 32-bit hw=1: 0x12800000 | 1<<21 | 0x0F0F<<5 | 1" },
	{ "movz x1, #65535", 0xD29FFFE1U, "MOVZ imm16 maximum: 0xD2800000 | 65535<<5 | 1" },
	{ "mov x1, #0", 0xD2800001U, "rule 1: zero is one chunk: MOVZ #0: 0xD2800000 | 0<<5 | 1" },
	{ "mov x1, #1", 0xD2800021U, "rule 1: MOVZ: 0xD2800000 | 1<<5 | 1" },
	{ "mov x1, #0xffff", 0xD29FFFE1U, "rule 1: MOVZ: 0xD2800000 | 0xFFFF<<5 | 1" },
	{ "mov x1, #0x10000", 0xD2A00021U, "rule 1: MOVZ #1, lsl #16 (hw=1): 0xD2800000 | 1<<21 | 1<<5 | 1" },
	{ "mov x1, #0x120000000000", 0xD2C24001U, "rule 1: chunk 2 holds 0x1200: 0xD2800000 | 2<<21 | 0x1200<<5 | 1" },
	{ "mov x1, #0x1234000000000000", 0xD2E24681U, "rule 1: chunk 3 holds 0x1234: 0xD2800000 | 3<<21 | 0x1234<<5 | 1" },
	{ "mov x1, #-1", 0x92800001U, "rule 2: the complement is 0, MOVN #0: 0x92800000 | 0<<5 | 1" },
	{ "mov x1, #-2", 0x92800021U, "rule 2: the complement is 1, MOVN #1: 0x92800000 | 1<<5 | 1" },
	{ "mov x1, #-0x10000", 0x929FFFE1U, "rule 2: the complement is 0xFFFF: 0x92800000 | 0xFFFF<<5 | 1" },
	{ "mov x1, #0xffffffffffff1234", 0x929DB961U, "rule 2: ~0xFFFFFFFFFFFF1234 = 0xEDCB: 0x92800000 | 0xEDCB<<5 | 1" },
	{ "mov x1, #0xffff0000ffffffff", 0x92DFFFE1U, "rule 2: ~ = 0x0000FFFF00000000, chunk 2 holds 0xFFFF: MOVN #0xFFFF, lsl #32: 0x92800000 | 2<<21 | 0xFFFF<<5 | 1" },
	{ "mov w1, #0xffff0000", 0x52BFFFE1U, "rule 1, 32-bit: chunk 1 holds 0xFFFF: 0x52800000 | 1<<21 | 0xFFFF<<5 | 1" },
	{ "mov w1, #-1", 0x12800001U, "rule 2, 32-bit: the complement is 0: 0x12800000 | 0<<5 | 1" },
	{ "mov w1, #0xffffffff", 0x12800001U, "rule 2, 32-bit: 0xFFFFFFFF is -1: 0x12800000 | 0<<5 | 1" },
	{ "mov w1, #-2", 0x12800021U, "rule 2, 32-bit: MOVN #1: 0x12800000 | 1<<5 | 1" },
	{ "mov w1, #-0x80000000", 0x52B00001U, "rule 1, 32-bit: 0x80000000 is chunk 1 = 0x8000: 0x52800000 | 1<<21 | 0x8000<<5 | 1" },
	{ "mov x1, #0x5555555555555555", 0xB200F3E1U, "rule 3: ORR (immediate) from the zero register: N=0 immr=0 imms=0b111100: 0xB2000000 | 0<<22 | 0<<16 | 0x3C<<10 | 31<<5 | 1" },
	{ "mov x1, #0xffffffff", 0xB2407FE1U, "rule 3: 32 ones (two chunks of 0xFFFF): N=1 immr=0 imms=31: 0xB2000000 | 1<<22 | 0<<16 | 31<<10 | 31<<5 | 1" },
	{ "mov x1, #0x00ff00ff00ff00ff", 0xB2009FE1U, "rule 3: element 16, eight ones: 0xB2000000 | 0<<22 | 0<<16 | 0x27<<10 | 31<<5 | 1" },
	{ "mov x1, #0xfffffffffffffff0", 0x928001E1U, "rule 2 comes before rule 3: the complement is 0xF, MOVN #0xF: 0x92800000 | 0xF<<5 | 1" },
	{ "mov w1, #0x55555555", 0x3200F3E1U, "rule 3, 32-bit: ORR (immediate) element 2: 0x32000000 | 0<<22 | 0<<16 | 0x3C<<10 | 31<<5 | 1" }
};

/*
 * LSL, LSR and ASR by an immediate and by a register, the sign and zero extends, the byte reversals and CSET.
 */
static const struct a64_vector shift_vectors[] = {
	{ "lsl x1, x2, #0", 0xD340FC41U, "UBFM 64-bit: lsl #0 is immr=0 imms=63: 0xD3400000 | 0<<16 | 63<<10 | 2<<5 | 1" },
	{ "lsr x1, x2, #0", 0xD340FC41U, "UBFM 64-bit: lsr #0 is immr=0 imms=63: 0xD3400000 | 0<<16 | 63<<10 | 2<<5 | 1" },
	{ "asr x1, x2, #0", 0x9340FC41U, "SBFM 64-bit: asr #0 is immr=0 imms=63: 0x93400000 | 0<<16 | 63<<10 | 2<<5 | 1" },
	{ "lsl x1, x2, #1", 0xD37FF841U, "UBFM 64-bit: lsl #1 is immr=63 imms=62: 0xD3400000 | 63<<16 | 62<<10 | 2<<5 | 1" },
	{ "lsr x1, x2, #1", 0xD341FC41U, "UBFM 64-bit: lsr #1 is immr=1 imms=63: 0xD3400000 | 1<<16 | 63<<10 | 2<<5 | 1" },
	{ "asr x1, x2, #1", 0x9341FC41U, "SBFM 64-bit: asr #1 is immr=1 imms=63: 0x93400000 | 1<<16 | 63<<10 | 2<<5 | 1" },
	{ "lsl x1, x2, #3", 0xD37DF041U, "UBFM 64-bit: lsl #3 is immr=61 imms=60: 0xD3400000 | 61<<16 | 60<<10 | 2<<5 | 1" },
	{ "lsr x1, x2, #3", 0xD343FC41U, "UBFM 64-bit: lsr #3 is immr=3 imms=63: 0xD3400000 | 3<<16 | 63<<10 | 2<<5 | 1" },
	{ "asr x1, x2, #3", 0x9343FC41U, "SBFM 64-bit: asr #3 is immr=3 imms=63: 0x93400000 | 3<<16 | 63<<10 | 2<<5 | 1" },
	{ "lsl x1, x2, #31", 0xD3618041U, "UBFM 64-bit: lsl #31 is immr=33 imms=32: 0xD3400000 | 33<<16 | 32<<10 | 2<<5 | 1" },
	{ "lsr x1, x2, #31", 0xD35FFC41U, "UBFM 64-bit: lsr #31 is immr=31 imms=63: 0xD3400000 | 31<<16 | 63<<10 | 2<<5 | 1" },
	{ "asr x1, x2, #31", 0x935FFC41U, "SBFM 64-bit: asr #31 is immr=31 imms=63: 0x93400000 | 31<<16 | 63<<10 | 2<<5 | 1" },
	{ "lsl x1, x2, #32", 0xD3607C41U, "UBFM 64-bit: lsl #32 is immr=32 imms=31: 0xD3400000 | 32<<16 | 31<<10 | 2<<5 | 1" },
	{ "lsr x1, x2, #32", 0xD360FC41U, "UBFM 64-bit: lsr #32 is immr=32 imms=63: 0xD3400000 | 32<<16 | 63<<10 | 2<<5 | 1" },
	{ "asr x1, x2, #32", 0x9360FC41U, "SBFM 64-bit: asr #32 is immr=32 imms=63: 0x93400000 | 32<<16 | 63<<10 | 2<<5 | 1" },
	{ "lsl x1, x2, #63", 0xD3410041U, "UBFM 64-bit: lsl #63 is immr=1 imms=0: 0xD3400000 | 1<<16 | 0<<10 | 2<<5 | 1" },
	{ "lsr x1, x2, #63", 0xD37FFC41U, "UBFM 64-bit: lsr #63 is immr=63 imms=63: 0xD3400000 | 63<<16 | 63<<10 | 2<<5 | 1" },
	{ "asr x1, x2, #63", 0x937FFC41U, "SBFM 64-bit: asr #63 is immr=63 imms=63: 0x93400000 | 63<<16 | 63<<10 | 2<<5 | 1" },
	{ "lsl w1, w2, #0", 0x53007C41U, "UBFM 32-bit: lsl #0 is immr=0 imms=31: 0x53000000 | 0<<16 | 31<<10 | 2<<5 | 1" },
	{ "lsr w1, w2, #0", 0x53007C41U, "UBFM 32-bit: lsr #0: 0x53000000 | 0<<16 | 31<<10 | 2<<5 | 1" },
	{ "asr w1, w2, #0", 0x13007C41U, "SBFM 32-bit: asr #0: 0x13000000 | 0<<16 | 31<<10 | 2<<5 | 1" },
	{ "lsl w1, w2, #1", 0x531F7841U, "UBFM 32-bit: lsl #1 is immr=31 imms=30: 0x53000000 | 31<<16 | 30<<10 | 2<<5 | 1" },
	{ "lsr w1, w2, #1", 0x53017C41U, "UBFM 32-bit: lsr #1: 0x53000000 | 1<<16 | 31<<10 | 2<<5 | 1" },
	{ "asr w1, w2, #1", 0x13017C41U, "SBFM 32-bit: asr #1: 0x13000000 | 1<<16 | 31<<10 | 2<<5 | 1" },
	{ "lsl w1, w2, #3", 0x531D7041U, "UBFM 32-bit: lsl #3 is immr=29 imms=28: 0x53000000 | 29<<16 | 28<<10 | 2<<5 | 1" },
	{ "lsr w1, w2, #3", 0x53037C41U, "UBFM 32-bit: lsr #3: 0x53000000 | 3<<16 | 31<<10 | 2<<5 | 1" },
	{ "asr w1, w2, #3", 0x13037C41U, "SBFM 32-bit: asr #3: 0x13000000 | 3<<16 | 31<<10 | 2<<5 | 1" },
	{ "lsl w1, w2, #16", 0x53103C41U, "UBFM 32-bit: lsl #16 is immr=16 imms=15: 0x53000000 | 16<<16 | 15<<10 | 2<<5 | 1" },
	{ "lsr w1, w2, #16", 0x53107C41U, "UBFM 32-bit: lsr #16: 0x53000000 | 16<<16 | 31<<10 | 2<<5 | 1" },
	{ "asr w1, w2, #16", 0x13107C41U, "SBFM 32-bit: asr #16: 0x13000000 | 16<<16 | 31<<10 | 2<<5 | 1" },
	{ "lsl w1, w2, #31", 0x53010041U, "UBFM 32-bit: lsl #31 is immr=1 imms=0: 0x53000000 | 1<<16 | 0<<10 | 2<<5 | 1" },
	{ "lsr w1, w2, #31", 0x531F7C41U, "UBFM 32-bit: lsr #31: 0x53000000 | 31<<16 | 31<<10 | 2<<5 | 1" },
	{ "asr w1, w2, #31", 0x131F7C41U, "SBFM 32-bit: asr #31: 0x13000000 | 31<<16 | 31<<10 | 2<<5 | 1" },
	{ "lsl x1, x2, x3", 0x9AC32041U, "LSLV 64-bit: 0x9AC00000 | 8192 | 3<<16 | 2<<5 | 1" },
	{ "lsl w1, w2, w3", 0x1AC32041U, "LSLV 32-bit: 0x1AC00000 | 8192 | 3<<16 | 2<<5 | 1" },
	{ "lsr x1, x2, x3", 0x9AC32441U, "LSRV 64-bit: 0x9AC00000 | 9216 | 3<<16 | 2<<5 | 1" },
	{ "lsr w1, w2, w3", 0x1AC32441U, "LSRV 32-bit: 0x1AC00000 | 9216 | 3<<16 | 2<<5 | 1" },
	{ "asr x1, x2, x3", 0x9AC32841U, "ASRV 64-bit: 0x9AC00000 | 10240 | 3<<16 | 2<<5 | 1" },
	{ "asr w1, w2, w3", 0x1AC32841U, "ASRV 32-bit: 0x1AC00000 | 10240 | 3<<16 | 2<<5 | 1" },
	{ "sxtb x1, w2", 0x93401C41U, "SBFM 64-bit immr=0 imms=7: 0x93400000 | 0<<16 | 7<<10 | 2<<5 | 1" },
	{ "sxtb w1, w2", 0x13001C41U, "SBFM 32-bit immr=0 imms=7: 0x13000000 | 0<<16 | 7<<10 | 2<<5 | 1" },
	{ "sxth x1, w2", 0x93403C41U, "SBFM 64-bit immr=0 imms=15: 0x93400000 | 0<<16 | 15<<10 | 2<<5 | 1" },
	{ "sxth w1, w2", 0x13003C41U, "SBFM 32-bit immr=0 imms=15: 0x13000000 | 0<<16 | 15<<10 | 2<<5 | 1" },
	{ "sxtw x1, w2", 0x93407C41U, "SBFM 64-bit immr=0 imms=31: 0x93400000 | 0<<16 | 31<<10 | 2<<5 | 1" },
	{ "uxtb w1, w2", 0x53001C41U, "UBFM 32-bit immr=0 imms=7: 0x53000000 | 0<<16 | 7<<10 | 2<<5 | 1" },
	{ "uxth w1, w2", 0x53003C41U, "UBFM 32-bit immr=0 imms=15: 0x53000000 | 0<<16 | 15<<10 | 2<<5 | 1" },
	{ "rev x1, x2", 0xDAC00C41U, "REV 64-bit: opc=11: 0xDAC00C00 | 2<<5 | 1" },
	{ "rev w1, w2", 0x5AC00841U, "REV 32-bit: opc=10: 0x5AC00800 | 2<<5 | 1" },
	{ "rev16 x1, x2", 0xDAC00441U, "REV16 64-bit: opcode=000001: 0xDAC00400 | 2<<5 | 1" },
	{ "rev16 w1, w2", 0x5AC00441U, "REV16 32-bit: 0x5AC00400 | 2<<5 | 1" },
	{ "cset w1, eq", 0x1A9F17E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond eq=0, written 1: 0x1A9F07E0 | 1<<12 | 1" },
	{ "cset x1, eq", 0x9A9F17E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 1<<12 | 1" },
	{ "cset w1, ne", 0x1A9F07E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond ne=1, written 0: 0x1A9F07E0 | 0<<12 | 1" },
	{ "cset x1, ne", 0x9A9F07E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 0<<12 | 1" },
	{ "cset w1, cs", 0x1A9F37E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond cs=2, written 3: 0x1A9F07E0 | 3<<12 | 1" },
	{ "cset x1, cs", 0x9A9F37E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 3<<12 | 1" },
	{ "cset w1, hs", 0x1A9F37E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond hs=2, written 3: 0x1A9F07E0 | 3<<12 | 1" },
	{ "cset x1, hs", 0x9A9F37E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 3<<12 | 1" },
	{ "cset w1, cc", 0x1A9F27E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond cc=3, written 2: 0x1A9F07E0 | 2<<12 | 1" },
	{ "cset x1, cc", 0x9A9F27E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 2<<12 | 1" },
	{ "cset w1, lo", 0x1A9F27E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond lo=3, written 2: 0x1A9F07E0 | 2<<12 | 1" },
	{ "cset x1, lo", 0x9A9F27E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 2<<12 | 1" },
	{ "cset w1, mi", 0x1A9F57E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond mi=4, written 5: 0x1A9F07E0 | 5<<12 | 1" },
	{ "cset x1, mi", 0x9A9F57E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 5<<12 | 1" },
	{ "cset w1, pl", 0x1A9F47E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond pl=5, written 4: 0x1A9F07E0 | 4<<12 | 1" },
	{ "cset x1, pl", 0x9A9F47E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 4<<12 | 1" },
	{ "cset w1, vs", 0x1A9F77E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond vs=6, written 7: 0x1A9F07E0 | 7<<12 | 1" },
	{ "cset x1, vs", 0x9A9F77E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 7<<12 | 1" },
	{ "cset w1, vc", 0x1A9F67E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond vc=7, written 6: 0x1A9F07E0 | 6<<12 | 1" },
	{ "cset x1, vc", 0x9A9F67E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 6<<12 | 1" },
	{ "cset w1, hi", 0x1A9F97E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond hi=8, written 9: 0x1A9F07E0 | 9<<12 | 1" },
	{ "cset x1, hi", 0x9A9F97E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 9<<12 | 1" },
	{ "cset w1, ls", 0x1A9F87E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond ls=9, written 8: 0x1A9F07E0 | 8<<12 | 1" },
	{ "cset x1, ls", 0x9A9F87E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 8<<12 | 1" },
	{ "cset w1, ge", 0x1A9FB7E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond ge=10, written 11: 0x1A9F07E0 | 11<<12 | 1" },
	{ "cset x1, ge", 0x9A9FB7E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 11<<12 | 1" },
	{ "cset w1, lt", 0x1A9FA7E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond lt=11, written 10: 0x1A9F07E0 | 10<<12 | 1" },
	{ "cset x1, lt", 0x9A9FA7E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 10<<12 | 1" },
	{ "cset w1, gt", 0x1A9FD7E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond gt=12, written 13: 0x1A9F07E0 | 13<<12 | 1" },
	{ "cset x1, gt", 0x9A9FD7E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 13<<12 | 1" },
	{ "cset w1, le", 0x1A9FC7E1U, "CSINC 32-bit Wd, WZR, WZR with the inverted condition: cond le=13, written 12: 0x1A9F07E0 | 12<<12 | 1" },
	{ "cset x1, le", 0x9A9FC7E1U, "CSINC 64-bit Xd, XZR, XZR with the inverted condition: 0x9A9F07E0 | 12<<12 | 1" }
};

/*
 * Conditional select and compare, multiply, the one- and two-source operations, CRC32, the bitfield moves and their aliases, and extract.
 */
static const struct a64_vector dp_vectors[] = {
	{ "csel x1, x2, x3, eq", 0x9A830041U, "CSEL 64-bit: sf=1, cond eq=0 in 15:12: 0x9A800000 | 3<<16 | 0<<12 | 2<<5 | 1" },
	{ "csel w4, w5, w6, gt", 0x1A86C0A4U, "CSEL 32-bit: cond gt=12: 0x1A800000 | 6<<16 | 12<<12 | 5<<5 | 4" },
	{ "csinc x1, x2, x3, eq", 0x9A830441U, "CSINC 64-bit: sf=1, cond eq=0 in 15:12: 0x9A800400 | 3<<16 | 0<<12 | 2<<5 | 1" },
	{ "csinc w4, w5, w6, gt", 0x1A86C4A4U, "CSINC 32-bit: cond gt=12: 0x1A800400 | 6<<16 | 12<<12 | 5<<5 | 4" },
	{ "csinv x1, x2, x3, eq", 0xDA830041U, "CSINV 64-bit: sf=1, cond eq=0 in 15:12: 0xDA800000 | 3<<16 | 0<<12 | 2<<5 | 1" },
	{ "csinv w4, w5, w6, gt", 0x5A86C0A4U, "CSINV 32-bit: cond gt=12: 0x5A800000 | 6<<16 | 12<<12 | 5<<5 | 4" },
	{ "csneg x1, x2, x3, eq", 0xDA830441U, "CSNEG 64-bit: sf=1, cond eq=0 in 15:12: 0xDA800400 | 3<<16 | 0<<12 | 2<<5 | 1" },
	{ "csneg w4, w5, w6, gt", 0x5A86C4A4U, "CSNEG 32-bit: cond gt=12: 0x5A800400 | 6<<16 | 12<<12 | 5<<5 | 4" },
	{ "csel x30, xzr, x29, al", 0x9A9DE3FEU, "CSEL with the condition al and the zero register as Rn: 0x9A800000 | 29<<16 | 14<<12 | 31<<5 | 30" },
	{ "csinc w1, wzr, wzr, al", 0x1A9FE7E1U, "CSINC al with both sources ZR (no alias takes al): 0x1A800400 | 31<<16 | 14<<12 | 31<<5 | 1" },
	{ "csetm x1, ne", 0xDA9F03E1U, "CSETM 64-bit: CSINV Rd, XZR, XZR with ne inverted to eq=0: 0xDA9F03E0 | 0<<12 | 1" },
	{ "csetm w7, lo", 0x5A9F23E7U, "CSETM 32-bit: lo=3 inverted to hs=2: 0x5A9F03E0 | 2<<12 | 7" },
	{ "cset x2, lt", 0x9A9FA7E2U, "CSET 64-bit: lt=11 inverted to ge=10: 0x9A9F07E0 | 10<<12 | 2" },
	{ "cinc x1, x2, ne", 0x9A820441U, "CINC 64-bit: Rn = Rm = 2, ne=1 inverted to eq=0: 0x9A800400 | 2<<16 | 0<<12 | 2<<5 | 1" },
	{ "cinc w3, w4, mi", 0x1A845483U, "CINC 32-bit: mi=4 inverted to pl=5: 0x1A800400 | 4<<16 | 5<<12 | 4<<5 | 3" },
	{ "cinv x1, x2, ne", 0xDA820041U, "CINV 64-bit: Rn = Rm = 2, ne=1 inverted to eq=0: 0xDA800000 | 2<<16 | 0<<12 | 2<<5 | 1" },
	{ "cinv w3, w4, mi", 0x5A845083U, "CINV 32-bit: mi=4 inverted to pl=5: 0x5A800000 | 4<<16 | 5<<12 | 4<<5 | 3" },
	{ "cneg x1, x2, ne", 0xDA820441U, "CNEG 64-bit: Rn = Rm = 2, ne=1 inverted to eq=0: 0xDA800400 | 2<<16 | 0<<12 | 2<<5 | 1" },
	{ "cneg w3, w4, mi", 0x5A845483U, "CNEG 32-bit: mi=4 inverted to pl=5: 0x5A800400 | 4<<16 | 5<<12 | 4<<5 | 3" },
	{ "ccmn x1, #31, #15, hs", 0xBA5F282FU, "CCMN immediate 64-bit: imm5=31, hs=2, nzcv=15: 0xBA400800 | 31<<16 | 2<<12 | 1<<5 | 15" },
	{ "ccmn w5, #0, #4, al", 0x3A40E8A4U, "CCMN immediate 32-bit: imm5=0, al=14, nzcv=4: 0x3A400800 | 0<<16 | 14<<12 | 5<<5 | 4" },
	{ "ccmn x1, x2, #4, eq", 0xBA420024U, "CCMN register 64-bit: Rm=2, eq=0, nzcv=4: 0xBA400000 | 2<<16 | 0<<12 | 1<<5 | 4" },
	{ "ccmn w1, wzr, #0, lt", 0x3A5FB020U, "CCMN register 32-bit: Rm=31, lt=11, nzcv=0: 0x3A400000 | 31<<16 | 11<<12 | 1<<5 | 0" },
	{ "ccmp x1, #31, #15, hs", 0xFA5F282FU, "CCMP immediate 64-bit: imm5=31, hs=2, nzcv=15: 0xFA400800 | 31<<16 | 2<<12 | 1<<5 | 15" },
	{ "ccmp w5, #0, #4, al", 0x7A40E8A4U, "CCMP immediate 32-bit: imm5=0, al=14, nzcv=4: 0x7A400800 | 0<<16 | 14<<12 | 5<<5 | 4" },
	{ "ccmp x1, x2, #4, eq", 0xFA420024U, "CCMP register 64-bit: Rm=2, eq=0, nzcv=4: 0xFA400000 | 2<<16 | 0<<12 | 1<<5 | 4" },
	{ "ccmp w1, wzr, #0, lt", 0x7A5FB020U, "CCMP register 32-bit: Rm=31, lt=11, nzcv=0: 0x7A400000 | 31<<16 | 11<<12 | 1<<5 | 0" },
	{ "madd x1, x2, x3, x4", 0x9B031041U, "MADD 64-bit: Ra in 14:10: 0x9B000000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "madd w1, w2, w3, wzr", 0x1B037C41U, "MADD 32-bit with Ra = ZR: 0x1B000000 | 3<<16 | 31<<10 | 2<<5 | 1" },
	{ "msub x1, x2, x3, x4", 0x9B039041U, "MSUB 64-bit: Ra in 14:10: 0x9B008000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "msub w1, w2, w3, wzr", 0x1B03FC41U, "MSUB 32-bit with Ra = ZR: 0x1B008000 | 3<<16 | 31<<10 | 2<<5 | 1" },
	{ "mneg x1, x2, x3", 0x9B03FC41U, "MNEG 64-bit: MSUB with Ra = 31: 0x9B00FC00 | 3<<16 | 2<<5 | 1" },
	{ "mneg w1, w2, w3", 0x1B03FC41U, "MNEG 32-bit: MSUB with Ra = 31: 0x1B00FC00 | 3<<16 | 2<<5 | 1" },
	{ "mul x1, x2, x3", 0x9B037C41U, "MUL 64-bit: MADD with Ra = 31: 0x9B007C00 | 3<<16 | 2<<5 | 1" },
	{ "smaddl x1, w2, w3, x4", 0x9B231041U, "SMADDL: 32-bit sources, 64-bit addend and result: 0x9B200000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "smsubl x1, w2, w3, x4", 0x9B239041U, "SMSUBL: 32-bit sources, 64-bit addend and result: 0x9B208000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "umaddl x1, w2, w3, x4", 0x9BA31041U, "UMADDL: 32-bit sources, 64-bit addend and result: 0x9BA00000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "umsubl x1, w2, w3, x4", 0x9BA39041U, "UMSUBL: 32-bit sources, 64-bit addend and result: 0x9BA08000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "smull x1, w2, w3", 0x9B237C41U, "SMULL: the long multiply with Ra = 31: 0x9B207C00 | 3<<16 | 2<<5 | 1" },
	{ "smnegl x1, w2, w3", 0x9B23FC41U, "SMNEGL: the long multiply with Ra = 31: 0x9B20FC00 | 3<<16 | 2<<5 | 1" },
	{ "umull x1, w2, w3", 0x9BA37C41U, "UMULL: the long multiply with Ra = 31: 0x9BA07C00 | 3<<16 | 2<<5 | 1" },
	{ "umnegl x1, w2, w3", 0x9BA3FC41U, "UMNEGL: the long multiply with Ra = 31: 0x9BA0FC00 | 3<<16 | 2<<5 | 1" },
	{ "smulh x1, x2, x3", 0x9B437C41U, "SMULH: op31=010, Ra = 31: 0x9B407C00 | 3<<16 | 2<<5 | 1" },
	{ "umulh x30, xzr, x0", 0x9BC07FFEU, "UMULH: op31=110, Ra = 31: 0x9BC07C00 | 0<<16 | 31<<5 | 30" },
	{ "rbit x1, x2", 0xDAC00041U, "RBIT 64-bit: 0xDAC00000 | 2<<5 | 1" },
	{ "rbit w1, w2", 0x5AC00041U, "RBIT 32-bit: 0x5AC00000 | 2<<5 | 1" },
	{ "clz x1, x2", 0xDAC01041U, "CLZ 64-bit: 0xDAC01000 | 2<<5 | 1" },
	{ "clz w1, w2", 0x5AC01041U, "CLZ 32-bit: 0x5AC01000 | 2<<5 | 1" },
	{ "cls x1, x2", 0xDAC01441U, "CLS 64-bit: 0xDAC01400 | 2<<5 | 1" },
	{ "cls w1, w2", 0x5AC01441U, "CLS 32-bit: 0x5AC01400 | 2<<5 | 1" },
	{ "rev32 x1, x2", 0xDAC00841U, "REV32: opc=10 of the 64-bit data processing (1 source): 0xDAC00800 | 2<<5 | 1" },
	{ "rev64 x1, x2", 0xDAC00C41U, "REV64: the other name of REV 64-bit, opc=11: 0xDAC00C00 | 2<<5 | 1" },
	{ "lslv x1, x2, x3", 0x9AC32041U, "LSLV 64-bit: 0x9AC02000 | 3<<16 | 2<<5 | 1" },
	{ "lslv w1, w2, w3", 0x1AC32041U, "LSLV 32-bit: 0x1AC02000 | 3<<16 | 2<<5 | 1" },
	{ "lsrv x1, x2, x3", 0x9AC32441U, "LSRV 64-bit: 0x9AC02400 | 3<<16 | 2<<5 | 1" },
	{ "lsrv w1, w2, w3", 0x1AC32441U, "LSRV 32-bit: 0x1AC02400 | 3<<16 | 2<<5 | 1" },
	{ "asrv x1, x2, x3", 0x9AC32841U, "ASRV 64-bit: 0x9AC02800 | 3<<16 | 2<<5 | 1" },
	{ "asrv w1, w2, w3", 0x1AC32841U, "ASRV 32-bit: 0x1AC02800 | 3<<16 | 2<<5 | 1" },
	{ "rorv x1, x2, x3", 0x9AC32C41U, "RORV 64-bit: 0x9AC02C00 | 3<<16 | 2<<5 | 1" },
	{ "rorv w1, w2, w3", 0x1AC32C41U, "RORV 32-bit: 0x1AC02C00 | 3<<16 | 2<<5 | 1" },
	{ "ror x1, x2, x3", 0x9AC32C41U, "ROR (register) 64-bit: RORV: 0x9AC02C00 | 3<<16 | 2<<5 | 1" },
	{ "ror w1, w2, w3", 0x1AC32C41U, "ROR (register) 32-bit: RORV: 0x1AC02C00 | 3<<16 | 2<<5 | 1" },
	{ "crc32b w1, w2, w3", 0x1AC34041U, "CRC32B: sf=0: 0x1AC04000 | 3<<16 | 2<<5 | 1" },
	{ "crc32h w1, w2, w3", 0x1AC34441U, "CRC32H: sf=0: 0x1AC04400 | 3<<16 | 2<<5 | 1" },
	{ "crc32w w1, w2, w3", 0x1AC34841U, "CRC32W: sf=0: 0x1AC04800 | 3<<16 | 2<<5 | 1" },
	{ "crc32cb w1, w2, w3", 0x1AC35041U, "CRC32CB: sf=0: 0x1AC05000 | 3<<16 | 2<<5 | 1" },
	{ "crc32ch w1, w2, w3", 0x1AC35441U, "CRC32CH: sf=0: 0x1AC05400 | 3<<16 | 2<<5 | 1" },
	{ "crc32cw w1, w2, w3", 0x1AC35841U, "CRC32CW: sf=0: 0x1AC05800 | 3<<16 | 2<<5 | 1" },
	{ "crc32x w1, w2, x3", 0x9AC34C41U, "CRC32X: sf=1, a 64-bit data register: 0x9AC04C00 | 3<<16 | 2<<5 | 1" },
	{ "crc32cx w1, w2, x3", 0x9AC35C41U, "CRC32CX: sf=1, C=1: 0x9AC05C00 | 3<<16 | 2<<5 | 1" },
	{ "sbfm x1, x2, #4, #11", 0x93442C41U, "SBFM 64-bit: sf=1 N=1, immr and imms as written: 0x93400000 | 4<<16 | 11<<10 | 2<<5 | 1" },
	{ "sbfm w1, w2, #31, #0", 0x131F0041U, "SBFM 32-bit: 0x13000000 | 31<<16 | 0<<10 | 2<<5 | 1" },
	{ "bfm x1, x2, #4, #11", 0xB3442C41U, "BFM 64-bit: sf=1 N=1, immr and imms as written: 0xB3400000 | 4<<16 | 11<<10 | 2<<5 | 1" },
	{ "bfm w1, w2, #31, #0", 0x331F0041U, "BFM 32-bit: 0x33000000 | 31<<16 | 0<<10 | 2<<5 | 1" },
	{ "ubfm x1, x2, #4, #11", 0xD3442C41U, "UBFM 64-bit: sf=1 N=1, immr and imms as written: 0xD3400000 | 4<<16 | 11<<10 | 2<<5 | 1" },
	{ "ubfm w1, w2, #31, #0", 0x531F0041U, "UBFM 32-bit: 0x53000000 | 31<<16 | 0<<10 | 2<<5 | 1" },
	{ "sbfx x1, x2, #4, #8", 0x93442C41U, "SBFX 64-bit: SBFM immr=lsb=4, imms=lsb+width-1=11: 0x93400000 | 4<<16 | 11<<10 | 2<<5 | 1" },
	{ "sbfx w1, w2, #3, #29", 0x13037C41U, "SBFX 32-bit: SBFM immr=3, imms=3+29-1=31: 0x13000000 | 3<<16 | 31<<10 | 2<<5 | 1" },
	{ "bfxil x1, x2, #4, #8", 0xB3442C41U, "BFXIL 64-bit: BFM immr=lsb=4, imms=lsb+width-1=11: 0xB3400000 | 4<<16 | 11<<10 | 2<<5 | 1" },
	{ "bfxil w1, w2, #3, #29", 0x33037C41U, "BFXIL 32-bit: BFM immr=3, imms=3+29-1=31: 0x33000000 | 3<<16 | 31<<10 | 2<<5 | 1" },
	{ "ubfx x1, x2, #4, #8", 0xD3442C41U, "UBFX 64-bit: UBFM immr=lsb=4, imms=lsb+width-1=11: 0xD3400000 | 4<<16 | 11<<10 | 2<<5 | 1" },
	{ "ubfx w1, w2, #3, #29", 0x53037C41U, "UBFX 32-bit: UBFM immr=3, imms=3+29-1=31: 0x53000000 | 3<<16 | 31<<10 | 2<<5 | 1" },
	{ "sbfiz x1, x2, #8, #4", 0x93780C41U, "SBFIZ 64-bit: SBFM immr=-8 mod 64=56, imms=width-1=3: 0x93400000 | 56<<16 | 3<<10 | 2<<5 | 1" },
	{ "sbfiz w1, w2, #0, #32", 0x13007C41U, "SBFIZ 32-bit: SBFM immr=-0 mod 32=0, imms=31: 0x13000000 | 0<<16 | 31<<10 | 2<<5 | 1" },
	{ "bfi x1, x2, #8, #4", 0xB3780C41U, "BFI 64-bit: BFM immr=-8 mod 64=56, imms=width-1=3: 0xB3400000 | 56<<16 | 3<<10 | 2<<5 | 1" },
	{ "bfi w1, w2, #0, #32", 0x33007C41U, "BFI 32-bit: BFM immr=-0 mod 32=0, imms=31: 0x33000000 | 0<<16 | 31<<10 | 2<<5 | 1" },
	{ "ubfiz x1, x2, #8, #4", 0xD3780C41U, "UBFIZ 64-bit: UBFM immr=-8 mod 64=56, imms=width-1=3: 0xD3400000 | 56<<16 | 3<<10 | 2<<5 | 1" },
	{ "ubfiz w1, w2, #0, #32", 0x53007C41U, "UBFIZ 32-bit: UBFM immr=-0 mod 32=0, imms=31: 0x53000000 | 0<<16 | 31<<10 | 2<<5 | 1" },
	{ "bfc x1, #8, #4", 0xB3780FE1U, "BFC 64-bit: BFM with Rn = 31, immr=56, imms=3: 0xB34003E0 | 56<<16 | 3<<10 | 1" },
	{ "bfc w1, #31, #1", 0x330103E1U, "BFC 32-bit: immr=-31 mod 32=1, imms=0: 0x330003E0 | 1<<16 | 0<<10 | 1" },
	{ "extr x1, x2, x3, #8", 0x93C32041U, "EXTR 64-bit: sf=1 N=1, lsb in imms: 0x93C00000 | 3<<16 | 8<<10 | 2<<5 | 1" },
	{ "extr w1, w2, w3, #31", 0x13837C41U, "EXTR 32-bit: 0x13800000 | 3<<16 | 31<<10 | 2<<5 | 1" },
	{ "ror x1, x2, #8", 0x93C22041U, "ROR (immediate) 64-bit: EXTR with Rn = Rm = 2: 0x93C00000 | 2<<16 | 8<<10 | 2<<5 | 1" },
	{ "ror w4, w5, #31", 0x13857CA4U, "ROR (immediate) 32-bit: EXTR with Rn = Rm = 5: 0x13800000 | 5<<16 | 31<<10 | 5<<5 | 4" },
	{ "sxtb x1, w2", 0x93401C41U, "SXTB 64-bit: SBFM immr=0 imms=7: 0x93401C00 | 2<<5 | 1" },
	{ "uxth w1, w2", 0x53003C41U, "UXTH: UBFM immr=0 imms=15: 0x53003C00 | 2<<5 | 1" }
};

/*
 * Loads and stores of every size and addressing mode, and of pairs.
 */
static const struct a64_vector ldst_vectors[] = {
	{ "ldr x7, [x3, #0]", 0xF9400067U, "LDR unsigned offset x: imm12 = 0/8: 0xf9400000 | 0<<10 | 3<<5 | 7" },
	{ "ldr x7, [x3, #8]", 0xF9400467U, "LDR unsigned offset x: imm12 = 8/8: 0xf9400000 | 1<<10 | 3<<5 | 7" },
	{ "ldr x7, [x3, #40]", 0xF9401467U, "LDR unsigned offset x: imm12 = 40/8: 0xf9400000 | 5<<10 | 3<<5 | 7" },
	{ "ldr x7, [x3, #32760]", 0xF97FFC67U, "LDR unsigned offset x: imm12 = 32760/8: 0xf9400000 | 4095<<10 | 3<<5 | 7" },
	{ "ldr x2, [sp]", 0xF94003E2U, "LDR with base sp: 0xf9400000 | 31<<5 | 2" },
	{ "str x7, [x3, #0]", 0xF9000067U, "STR unsigned offset x: imm12 = 0/8: 0xf9000000 | 0<<10 | 3<<5 | 7" },
	{ "str x7, [x3, #8]", 0xF9000467U, "STR unsigned offset x: imm12 = 8/8: 0xf9000000 | 1<<10 | 3<<5 | 7" },
	{ "str x7, [x3, #40]", 0xF9001467U, "STR unsigned offset x: imm12 = 40/8: 0xf9000000 | 5<<10 | 3<<5 | 7" },
	{ "str x7, [x3, #32760]", 0xF93FFC67U, "STR unsigned offset x: imm12 = 32760/8: 0xf9000000 | 4095<<10 | 3<<5 | 7" },
	{ "str x2, [sp]", 0xF90003E2U, "STR with base sp: 0xf9000000 | 31<<5 | 2" },
	{ "ldr w7, [x3, #0]", 0xB9400067U, "LDR unsigned offset w: imm12 = 0/4: 0xb9400000 | 0<<10 | 3<<5 | 7" },
	{ "ldr w7, [x3, #4]", 0xB9400467U, "LDR unsigned offset w: imm12 = 4/4: 0xb9400000 | 1<<10 | 3<<5 | 7" },
	{ "ldr w7, [x3, #20]", 0xB9401467U, "LDR unsigned offset w: imm12 = 20/4: 0xb9400000 | 5<<10 | 3<<5 | 7" },
	{ "ldr w7, [x3, #16380]", 0xB97FFC67U, "LDR unsigned offset w: imm12 = 16380/4: 0xb9400000 | 4095<<10 | 3<<5 | 7" },
	{ "ldr w2, [sp]", 0xB94003E2U, "LDR with base sp: 0xb9400000 | 31<<5 | 2" },
	{ "str w7, [x3, #0]", 0xB9000067U, "STR unsigned offset w: imm12 = 0/4: 0xb9000000 | 0<<10 | 3<<5 | 7" },
	{ "str w7, [x3, #4]", 0xB9000467U, "STR unsigned offset w: imm12 = 4/4: 0xb9000000 | 1<<10 | 3<<5 | 7" },
	{ "str w7, [x3, #20]", 0xB9001467U, "STR unsigned offset w: imm12 = 20/4: 0xb9000000 | 5<<10 | 3<<5 | 7" },
	{ "str w7, [x3, #16380]", 0xB93FFC67U, "STR unsigned offset w: imm12 = 16380/4: 0xb9000000 | 4095<<10 | 3<<5 | 7" },
	{ "str w2, [sp]", 0xB90003E2U, "STR with base sp: 0xb9000000 | 31<<5 | 2" },
	{ "ldr s7, [x3, #0]", 0xBD400067U, "LDR unsigned offset s: imm12 = 0/4: 0xbd400000 | 0<<10 | 3<<5 | 7" },
	{ "ldr s7, [x3, #4]", 0xBD400467U, "LDR unsigned offset s: imm12 = 4/4: 0xbd400000 | 1<<10 | 3<<5 | 7" },
	{ "ldr s7, [x3, #20]", 0xBD401467U, "LDR unsigned offset s: imm12 = 20/4: 0xbd400000 | 5<<10 | 3<<5 | 7" },
	{ "ldr s7, [x3, #16380]", 0xBD7FFC67U, "LDR unsigned offset s: imm12 = 16380/4: 0xbd400000 | 4095<<10 | 3<<5 | 7" },
	{ "ldr s2, [sp]", 0xBD4003E2U, "LDR with base sp: 0xbd400000 | 31<<5 | 2" },
	{ "str s7, [x3, #0]", 0xBD000067U, "STR unsigned offset s: imm12 = 0/4: 0xbd000000 | 0<<10 | 3<<5 | 7" },
	{ "str s7, [x3, #4]", 0xBD000467U, "STR unsigned offset s: imm12 = 4/4: 0xbd000000 | 1<<10 | 3<<5 | 7" },
	{ "str s7, [x3, #20]", 0xBD001467U, "STR unsigned offset s: imm12 = 20/4: 0xbd000000 | 5<<10 | 3<<5 | 7" },
	{ "str s7, [x3, #16380]", 0xBD3FFC67U, "STR unsigned offset s: imm12 = 16380/4: 0xbd000000 | 4095<<10 | 3<<5 | 7" },
	{ "str s2, [sp]", 0xBD0003E2U, "STR with base sp: 0xbd000000 | 31<<5 | 2" },
	{ "ldr d7, [x3, #0]", 0xFD400067U, "LDR unsigned offset d: imm12 = 0/8: 0xfd400000 | 0<<10 | 3<<5 | 7" },
	{ "ldr d7, [x3, #8]", 0xFD400467U, "LDR unsigned offset d: imm12 = 8/8: 0xfd400000 | 1<<10 | 3<<5 | 7" },
	{ "ldr d7, [x3, #40]", 0xFD401467U, "LDR unsigned offset d: imm12 = 40/8: 0xfd400000 | 5<<10 | 3<<5 | 7" },
	{ "ldr d7, [x3, #32760]", 0xFD7FFC67U, "LDR unsigned offset d: imm12 = 32760/8: 0xfd400000 | 4095<<10 | 3<<5 | 7" },
	{ "ldr d2, [sp]", 0xFD4003E2U, "LDR with base sp: 0xfd400000 | 31<<5 | 2" },
	{ "str d7, [x3, #0]", 0xFD000067U, "STR unsigned offset d: imm12 = 0/8: 0xfd000000 | 0<<10 | 3<<5 | 7" },
	{ "str d7, [x3, #8]", 0xFD000467U, "STR unsigned offset d: imm12 = 8/8: 0xfd000000 | 1<<10 | 3<<5 | 7" },
	{ "str d7, [x3, #40]", 0xFD001467U, "STR unsigned offset d: imm12 = 40/8: 0xfd000000 | 5<<10 | 3<<5 | 7" },
	{ "str d7, [x3, #32760]", 0xFD3FFC67U, "STR unsigned offset d: imm12 = 32760/8: 0xfd000000 | 4095<<10 | 3<<5 | 7" },
	{ "str d2, [sp]", 0xFD0003E2U, "STR with base sp: 0xfd000000 | 31<<5 | 2" },
	{ "ldr q7, [x3, #0]", 0x3DC00067U, "LDR unsigned offset q: imm12 = 0/16: 0x3dc00000 | 0<<10 | 3<<5 | 7" },
	{ "ldr q7, [x3, #16]", 0x3DC00467U, "LDR unsigned offset q: imm12 = 16/16: 0x3dc00000 | 1<<10 | 3<<5 | 7" },
	{ "ldr q7, [x3, #80]", 0x3DC01467U, "LDR unsigned offset q: imm12 = 80/16: 0x3dc00000 | 5<<10 | 3<<5 | 7" },
	{ "ldr q7, [x3, #65520]", 0x3DFFFC67U, "LDR unsigned offset q: imm12 = 65520/16: 0x3dc00000 | 4095<<10 | 3<<5 | 7" },
	{ "ldr q2, [sp]", 0x3DC003E2U, "LDR with base sp: 0x3dc00000 | 31<<5 | 2" },
	{ "str q7, [x3, #0]", 0x3D800067U, "STR unsigned offset q: imm12 = 0/16: 0x3d800000 | 0<<10 | 3<<5 | 7" },
	{ "str q7, [x3, #16]", 0x3D800467U, "STR unsigned offset q: imm12 = 16/16: 0x3d800000 | 1<<10 | 3<<5 | 7" },
	{ "str q7, [x3, #80]", 0x3D801467U, "STR unsigned offset q: imm12 = 80/16: 0x3d800000 | 5<<10 | 3<<5 | 7" },
	{ "str q7, [x3, #65520]", 0x3DBFFC67U, "STR unsigned offset q: imm12 = 65520/16: 0x3d800000 | 4095<<10 | 3<<5 | 7" },
	{ "str q2, [sp]", 0x3D8003E2U, "STR with base sp: 0x3d800000 | 31<<5 | 2" },
	{ "ldrb w5, [x6, #0]", 0x394000C5U, "LDRB unsigned offset: imm12 = 0/1: 0x39400000 | 0<<10 | 6<<5 | 5" },
	{ "ldrb w5, [x6, #3]", 0x39400CC5U, "LDRB unsigned offset: imm12 = 3/1: 0x39400000 | 3<<10 | 6<<5 | 5" },
	{ "ldrb w5, [x6, #4095]", 0x397FFCC5U, "LDRB unsigned offset: imm12 = 4095/1: 0x39400000 | 4095<<10 | 6<<5 | 5" },
	{ "strb w5, [x6, #0]", 0x390000C5U, "STRB unsigned offset: imm12 = 0/1: 0x39000000 | 0<<10 | 6<<5 | 5" },
	{ "strb w5, [x6, #3]", 0x39000CC5U, "STRB unsigned offset: imm12 = 3/1: 0x39000000 | 3<<10 | 6<<5 | 5" },
	{ "strb w5, [x6, #4095]", 0x393FFCC5U, "STRB unsigned offset: imm12 = 4095/1: 0x39000000 | 4095<<10 | 6<<5 | 5" },
	{ "ldrh w5, [x6, #0]", 0x794000C5U, "LDRH unsigned offset: imm12 = 0/2: 0x79400000 | 0<<10 | 6<<5 | 5" },
	{ "ldrh w5, [x6, #6]", 0x79400CC5U, "LDRH unsigned offset: imm12 = 6/2: 0x79400000 | 3<<10 | 6<<5 | 5" },
	{ "ldrh w5, [x6, #8190]", 0x797FFCC5U, "LDRH unsigned offset: imm12 = 8190/2: 0x79400000 | 4095<<10 | 6<<5 | 5" },
	{ "strh w5, [x6, #0]", 0x790000C5U, "STRH unsigned offset: imm12 = 0/2: 0x79000000 | 0<<10 | 6<<5 | 5" },
	{ "strh w5, [x6, #6]", 0x79000CC5U, "STRH unsigned offset: imm12 = 6/2: 0x79000000 | 3<<10 | 6<<5 | 5" },
	{ "strh w5, [x6, #8190]", 0x793FFCC5U, "STRH unsigned offset: imm12 = 8190/2: 0x79000000 | 4095<<10 | 6<<5 | 5" },
	{ "ldrsw x5, [x6, #8]", 0xB98008C5U, "LDRSW (immediate) unsigned offset: imm12 = 8/4: 0xB9800000 | 2<<10 | 6<<5 | 5" },
	{ "ldr x4, [x3, #-256]!", 0xF8500C64U, "LDR x pre-index: imm9 = -256: 0xf8400c00 | 256<<12 | 3<<5 | 4" },
	{ "str x4, [x3, #-256]!", 0xF8100C64U, "STR x pre-index: imm9 = -256: 0xf8000c00 | 256<<12 | 3<<5 | 4" },
	{ "ldr x4, [x3], #-256", 0xF8500464U, "LDR x post-index: imm9 = -256: 0xf8400400 | 256<<12 | 3<<5 | 4" },
	{ "str x4, [x3], #-256", 0xF8100464U, "STR x post-index: imm9 = -256: 0xf8000400 | 256<<12 | 3<<5 | 4" },
	{ "ldr x4, [x3, #-1]!", 0xF85FFC64U, "LDR x pre-index: imm9 = -1: 0xf8400c00 | 511<<12 | 3<<5 | 4" },
	{ "str x4, [x3, #-1]!", 0xF81FFC64U, "STR x pre-index: imm9 = -1: 0xf8000c00 | 511<<12 | 3<<5 | 4" },
	{ "ldr x4, [x3], #-1", 0xF85FF464U, "LDR x post-index: imm9 = -1: 0xf8400400 | 511<<12 | 3<<5 | 4" },
	{ "str x4, [x3], #-1", 0xF81FF464U, "STR x post-index: imm9 = -1: 0xf8000400 | 511<<12 | 3<<5 | 4" },
	{ "ldr x4, [x3, #0]!", 0xF8400C64U, "LDR x pre-index: imm9 = 0: 0xf8400c00 | 0<<12 | 3<<5 | 4" },
	{ "str x4, [x3, #0]!", 0xF8000C64U, "STR x pre-index: imm9 = 0: 0xf8000c00 | 0<<12 | 3<<5 | 4" },
	{ "ldr x4, [x3], #0", 0xF8400464U, "LDR x post-index: imm9 = 0: 0xf8400400 | 0<<12 | 3<<5 | 4" },
	{ "str x4, [x3], #0", 0xF8000464U, "STR x post-index: imm9 = 0: 0xf8000400 | 0<<12 | 3<<5 | 4" },
	{ "ldr x4, [x3, #8]!", 0xF8408C64U, "LDR x pre-index: imm9 = 8: 0xf8400c00 | 8<<12 | 3<<5 | 4" },
	{ "str x4, [x3, #8]!", 0xF8008C64U, "STR x pre-index: imm9 = 8: 0xf8000c00 | 8<<12 | 3<<5 | 4" },
	{ "ldr x4, [x3], #8", 0xF8408464U, "LDR x post-index: imm9 = 8: 0xf8400400 | 8<<12 | 3<<5 | 4" },
	{ "str x4, [x3], #8", 0xF8008464U, "STR x post-index: imm9 = 8: 0xf8000400 | 8<<12 | 3<<5 | 4" },
	{ "ldr x4, [x3, #255]!", 0xF84FFC64U, "LDR x pre-index: imm9 = 255: 0xf8400c00 | 255<<12 | 3<<5 | 4" },
	{ "str x4, [x3, #255]!", 0xF80FFC64U, "STR x pre-index: imm9 = 255: 0xf8000c00 | 255<<12 | 3<<5 | 4" },
	{ "ldr x4, [x3], #255", 0xF84FF464U, "LDR x post-index: imm9 = 255: 0xf8400400 | 255<<12 | 3<<5 | 4" },
	{ "str x4, [x3], #255", 0xF80FF464U, "STR x post-index: imm9 = 255: 0xf8000400 | 255<<12 | 3<<5 | 4" },
	{ "ldr w4, [x3, #-256]!", 0xB8500C64U, "LDR w pre-index: imm9 = -256: 0xb8400c00 | 256<<12 | 3<<5 | 4" },
	{ "str w4, [x3, #-256]!", 0xB8100C64U, "STR w pre-index: imm9 = -256: 0xb8000c00 | 256<<12 | 3<<5 | 4" },
	{ "ldr w4, [x3], #-256", 0xB8500464U, "LDR w post-index: imm9 = -256: 0xb8400400 | 256<<12 | 3<<5 | 4" },
	{ "str w4, [x3], #-256", 0xB8100464U, "STR w post-index: imm9 = -256: 0xb8000400 | 256<<12 | 3<<5 | 4" },
	{ "ldr w4, [x3, #-1]!", 0xB85FFC64U, "LDR w pre-index: imm9 = -1: 0xb8400c00 | 511<<12 | 3<<5 | 4" },
	{ "str w4, [x3, #-1]!", 0xB81FFC64U, "STR w pre-index: imm9 = -1: 0xb8000c00 | 511<<12 | 3<<5 | 4" },
	{ "ldr w4, [x3], #-1", 0xB85FF464U, "LDR w post-index: imm9 = -1: 0xb8400400 | 511<<12 | 3<<5 | 4" },
	{ "str w4, [x3], #-1", 0xB81FF464U, "STR w post-index: imm9 = -1: 0xb8000400 | 511<<12 | 3<<5 | 4" },
	{ "ldr w4, [x3, #0]!", 0xB8400C64U, "LDR w pre-index: imm9 = 0: 0xb8400c00 | 0<<12 | 3<<5 | 4" },
	{ "str w4, [x3, #0]!", 0xB8000C64U, "STR w pre-index: imm9 = 0: 0xb8000c00 | 0<<12 | 3<<5 | 4" },
	{ "ldr w4, [x3], #0", 0xB8400464U, "LDR w post-index: imm9 = 0: 0xb8400400 | 0<<12 | 3<<5 | 4" },
	{ "str w4, [x3], #0", 0xB8000464U, "STR w post-index: imm9 = 0: 0xb8000400 | 0<<12 | 3<<5 | 4" },
	{ "ldr w4, [x3, #8]!", 0xB8408C64U, "LDR w pre-index: imm9 = 8: 0xb8400c00 | 8<<12 | 3<<5 | 4" },
	{ "str w4, [x3, #8]!", 0xB8008C64U, "STR w pre-index: imm9 = 8: 0xb8000c00 | 8<<12 | 3<<5 | 4" },
	{ "ldr w4, [x3], #8", 0xB8408464U, "LDR w post-index: imm9 = 8: 0xb8400400 | 8<<12 | 3<<5 | 4" },
	{ "str w4, [x3], #8", 0xB8008464U, "STR w post-index: imm9 = 8: 0xb8000400 | 8<<12 | 3<<5 | 4" },
	{ "ldr w4, [x3, #255]!", 0xB84FFC64U, "LDR w pre-index: imm9 = 255: 0xb8400c00 | 255<<12 | 3<<5 | 4" },
	{ "str w4, [x3, #255]!", 0xB80FFC64U, "STR w pre-index: imm9 = 255: 0xb8000c00 | 255<<12 | 3<<5 | 4" },
	{ "ldr w4, [x3], #255", 0xB84FF464U, "LDR w post-index: imm9 = 255: 0xb8400400 | 255<<12 | 3<<5 | 4" },
	{ "str w4, [x3], #255", 0xB80FF464U, "STR w post-index: imm9 = 255: 0xb8000400 | 255<<12 | 3<<5 | 4" },
	{ "ldr s4, [x3, #-256]!", 0xBC500C64U, "LDR s pre-index: imm9 = -256: 0xbc400c00 | 256<<12 | 3<<5 | 4" },
	{ "str s4, [x3, #-256]!", 0xBC100C64U, "STR s pre-index: imm9 = -256: 0xbc000c00 | 256<<12 | 3<<5 | 4" },
	{ "ldr s4, [x3], #-256", 0xBC500464U, "LDR s post-index: imm9 = -256: 0xbc400400 | 256<<12 | 3<<5 | 4" },
	{ "str s4, [x3], #-256", 0xBC100464U, "STR s post-index: imm9 = -256: 0xbc000400 | 256<<12 | 3<<5 | 4" },
	{ "ldr s4, [x3, #-1]!", 0xBC5FFC64U, "LDR s pre-index: imm9 = -1: 0xbc400c00 | 511<<12 | 3<<5 | 4" },
	{ "str s4, [x3, #-1]!", 0xBC1FFC64U, "STR s pre-index: imm9 = -1: 0xbc000c00 | 511<<12 | 3<<5 | 4" },
	{ "ldr s4, [x3], #-1", 0xBC5FF464U, "LDR s post-index: imm9 = -1: 0xbc400400 | 511<<12 | 3<<5 | 4" },
	{ "str s4, [x3], #-1", 0xBC1FF464U, "STR s post-index: imm9 = -1: 0xbc000400 | 511<<12 | 3<<5 | 4" },
	{ "ldr s4, [x3, #0]!", 0xBC400C64U, "LDR s pre-index: imm9 = 0: 0xbc400c00 | 0<<12 | 3<<5 | 4" },
	{ "str s4, [x3, #0]!", 0xBC000C64U, "STR s pre-index: imm9 = 0: 0xbc000c00 | 0<<12 | 3<<5 | 4" },
	{ "ldr s4, [x3], #0", 0xBC400464U, "LDR s post-index: imm9 = 0: 0xbc400400 | 0<<12 | 3<<5 | 4" },
	{ "str s4, [x3], #0", 0xBC000464U, "STR s post-index: imm9 = 0: 0xbc000400 | 0<<12 | 3<<5 | 4" },
	{ "ldr s4, [x3, #8]!", 0xBC408C64U, "LDR s pre-index: imm9 = 8: 0xbc400c00 | 8<<12 | 3<<5 | 4" },
	{ "str s4, [x3, #8]!", 0xBC008C64U, "STR s pre-index: imm9 = 8: 0xbc000c00 | 8<<12 | 3<<5 | 4" },
	{ "ldr s4, [x3], #8", 0xBC408464U, "LDR s post-index: imm9 = 8: 0xbc400400 | 8<<12 | 3<<5 | 4" },
	{ "str s4, [x3], #8", 0xBC008464U, "STR s post-index: imm9 = 8: 0xbc000400 | 8<<12 | 3<<5 | 4" },
	{ "ldr s4, [x3, #255]!", 0xBC4FFC64U, "LDR s pre-index: imm9 = 255: 0xbc400c00 | 255<<12 | 3<<5 | 4" },
	{ "str s4, [x3, #255]!", 0xBC0FFC64U, "STR s pre-index: imm9 = 255: 0xbc000c00 | 255<<12 | 3<<5 | 4" },
	{ "ldr s4, [x3], #255", 0xBC4FF464U, "LDR s post-index: imm9 = 255: 0xbc400400 | 255<<12 | 3<<5 | 4" },
	{ "str s4, [x3], #255", 0xBC0FF464U, "STR s post-index: imm9 = 255: 0xbc000400 | 255<<12 | 3<<5 | 4" },
	{ "ldr d4, [x3, #-256]!", 0xFC500C64U, "LDR d pre-index: imm9 = -256: 0xfc400c00 | 256<<12 | 3<<5 | 4" },
	{ "str d4, [x3, #-256]!", 0xFC100C64U, "STR d pre-index: imm9 = -256: 0xfc000c00 | 256<<12 | 3<<5 | 4" },
	{ "ldr d4, [x3], #-256", 0xFC500464U, "LDR d post-index: imm9 = -256: 0xfc400400 | 256<<12 | 3<<5 | 4" },
	{ "str d4, [x3], #-256", 0xFC100464U, "STR d post-index: imm9 = -256: 0xfc000400 | 256<<12 | 3<<5 | 4" },
	{ "ldr d4, [x3, #-1]!", 0xFC5FFC64U, "LDR d pre-index: imm9 = -1: 0xfc400c00 | 511<<12 | 3<<5 | 4" },
	{ "str d4, [x3, #-1]!", 0xFC1FFC64U, "STR d pre-index: imm9 = -1: 0xfc000c00 | 511<<12 | 3<<5 | 4" },
	{ "ldr d4, [x3], #-1", 0xFC5FF464U, "LDR d post-index: imm9 = -1: 0xfc400400 | 511<<12 | 3<<5 | 4" },
	{ "str d4, [x3], #-1", 0xFC1FF464U, "STR d post-index: imm9 = -1: 0xfc000400 | 511<<12 | 3<<5 | 4" },
	{ "ldr d4, [x3, #0]!", 0xFC400C64U, "LDR d pre-index: imm9 = 0: 0xfc400c00 | 0<<12 | 3<<5 | 4" },
	{ "str d4, [x3, #0]!", 0xFC000C64U, "STR d pre-index: imm9 = 0: 0xfc000c00 | 0<<12 | 3<<5 | 4" },
	{ "ldr d4, [x3], #0", 0xFC400464U, "LDR d post-index: imm9 = 0: 0xfc400400 | 0<<12 | 3<<5 | 4" },
	{ "str d4, [x3], #0", 0xFC000464U, "STR d post-index: imm9 = 0: 0xfc000400 | 0<<12 | 3<<5 | 4" },
	{ "ldr d4, [x3, #8]!", 0xFC408C64U, "LDR d pre-index: imm9 = 8: 0xfc400c00 | 8<<12 | 3<<5 | 4" },
	{ "str d4, [x3, #8]!", 0xFC008C64U, "STR d pre-index: imm9 = 8: 0xfc000c00 | 8<<12 | 3<<5 | 4" },
	{ "ldr d4, [x3], #8", 0xFC408464U, "LDR d post-index: imm9 = 8: 0xfc400400 | 8<<12 | 3<<5 | 4" },
	{ "str d4, [x3], #8", 0xFC008464U, "STR d post-index: imm9 = 8: 0xfc000400 | 8<<12 | 3<<5 | 4" },
	{ "ldr d4, [x3, #255]!", 0xFC4FFC64U, "LDR d pre-index: imm9 = 255: 0xfc400c00 | 255<<12 | 3<<5 | 4" },
	{ "str d4, [x3, #255]!", 0xFC0FFC64U, "STR d pre-index: imm9 = 255: 0xfc000c00 | 255<<12 | 3<<5 | 4" },
	{ "ldr d4, [x3], #255", 0xFC4FF464U, "LDR d post-index: imm9 = 255: 0xfc400400 | 255<<12 | 3<<5 | 4" },
	{ "str d4, [x3], #255", 0xFC0FF464U, "STR d post-index: imm9 = 255: 0xfc000400 | 255<<12 | 3<<5 | 4" },
	{ "ldr q4, [x3, #-256]!", 0x3CD00C64U, "LDR q pre-index: imm9 = -256: 0x3cc00c00 | 256<<12 | 3<<5 | 4" },
	{ "str q4, [x3, #-256]!", 0x3C900C64U, "STR q pre-index: imm9 = -256: 0x3c800c00 | 256<<12 | 3<<5 | 4" },
	{ "ldr q4, [x3], #-256", 0x3CD00464U, "LDR q post-index: imm9 = -256: 0x3cc00400 | 256<<12 | 3<<5 | 4" },
	{ "str q4, [x3], #-256", 0x3C900464U, "STR q post-index: imm9 = -256: 0x3c800400 | 256<<12 | 3<<5 | 4" },
	{ "ldr q4, [x3, #-1]!", 0x3CDFFC64U, "LDR q pre-index: imm9 = -1: 0x3cc00c00 | 511<<12 | 3<<5 | 4" },
	{ "str q4, [x3, #-1]!", 0x3C9FFC64U, "STR q pre-index: imm9 = -1: 0x3c800c00 | 511<<12 | 3<<5 | 4" },
	{ "ldr q4, [x3], #-1", 0x3CDFF464U, "LDR q post-index: imm9 = -1: 0x3cc00400 | 511<<12 | 3<<5 | 4" },
	{ "str q4, [x3], #-1", 0x3C9FF464U, "STR q post-index: imm9 = -1: 0x3c800400 | 511<<12 | 3<<5 | 4" },
	{ "ldr q4, [x3, #0]!", 0x3CC00C64U, "LDR q pre-index: imm9 = 0: 0x3cc00c00 | 0<<12 | 3<<5 | 4" },
	{ "str q4, [x3, #0]!", 0x3C800C64U, "STR q pre-index: imm9 = 0: 0x3c800c00 | 0<<12 | 3<<5 | 4" },
	{ "ldr q4, [x3], #0", 0x3CC00464U, "LDR q post-index: imm9 = 0: 0x3cc00400 | 0<<12 | 3<<5 | 4" },
	{ "str q4, [x3], #0", 0x3C800464U, "STR q post-index: imm9 = 0: 0x3c800400 | 0<<12 | 3<<5 | 4" },
	{ "ldr q4, [x3, #8]!", 0x3CC08C64U, "LDR q pre-index: imm9 = 8: 0x3cc00c00 | 8<<12 | 3<<5 | 4" },
	{ "str q4, [x3, #8]!", 0x3C808C64U, "STR q pre-index: imm9 = 8: 0x3c800c00 | 8<<12 | 3<<5 | 4" },
	{ "ldr q4, [x3], #8", 0x3CC08464U, "LDR q post-index: imm9 = 8: 0x3cc00400 | 8<<12 | 3<<5 | 4" },
	{ "str q4, [x3], #8", 0x3C808464U, "STR q post-index: imm9 = 8: 0x3c800400 | 8<<12 | 3<<5 | 4" },
	{ "ldr q4, [x3, #255]!", 0x3CCFFC64U, "LDR q pre-index: imm9 = 255: 0x3cc00c00 | 255<<12 | 3<<5 | 4" },
	{ "str q4, [x3, #255]!", 0x3C8FFC64U, "STR q pre-index: imm9 = 255: 0x3c800c00 | 255<<12 | 3<<5 | 4" },
	{ "ldr q4, [x3], #255", 0x3CCFF464U, "LDR q post-index: imm9 = 255: 0x3cc00400 | 255<<12 | 3<<5 | 4" },
	{ "str q4, [x3], #255", 0x3C8FF464U, "STR q post-index: imm9 = 255: 0x3c800400 | 255<<12 | 3<<5 | 4" },
	{ "ldrb w1, [x2, #-1]!", 0x385FFC41U, "LDRB pre-index imm9=-1: 0x38400C00 | 0x1FF<<12 | 2<<5 | 1" },
	{ "strh w1, [x2], #-2", 0x781FE441U, "STRH post-index imm9=-2: 0x78000400 | (-2&0x1FF)<<12 | 2<<5 | 1" },
	{ "ldrsw x1, [x2, #-4]!", 0xB89FCC41U, "LDRSW pre-index: 0xB8800C00 | (-4&0x1FF)<<12 | 2<<5 | 1" },
	{ "ldur x5, [x6, #-256]", 0xF85000C5U, "LDUR X: imm9 = -256: 0xf8400000 | 256<<12 | 6<<5 | 5" },
	{ "ldur x5, [x6, #-8]", 0xF85F80C5U, "LDUR X: imm9 = -8: 0xf8400000 | 504<<12 | 6<<5 | 5" },
	{ "ldur x5, [x6, #-1]", 0xF85FF0C5U, "LDUR X: imm9 = -1: 0xf8400000 | 511<<12 | 6<<5 | 5" },
	{ "ldur x5, [x6, #0]", 0xF84000C5U, "LDUR X: imm9 = 0: 0xf8400000 | 0<<12 | 6<<5 | 5" },
	{ "ldur x5, [x6, #1]", 0xF84010C5U, "LDUR X: imm9 = 1: 0xf8400000 | 1<<12 | 6<<5 | 5" },
	{ "ldur x5, [x6, #255]", 0xF84FF0C5U, "LDUR X: imm9 = 255: 0xf8400000 | 255<<12 | 6<<5 | 5" },
	{ "stur x5, [x6, #-256]", 0xF81000C5U, "STUR X: imm9 = -256: 0xf8000000 | 256<<12 | 6<<5 | 5" },
	{ "stur x5, [x6, #-8]", 0xF81F80C5U, "STUR X: imm9 = -8: 0xf8000000 | 504<<12 | 6<<5 | 5" },
	{ "stur x5, [x6, #-1]", 0xF81FF0C5U, "STUR X: imm9 = -1: 0xf8000000 | 511<<12 | 6<<5 | 5" },
	{ "stur x5, [x6, #0]", 0xF80000C5U, "STUR X: imm9 = 0: 0xf8000000 | 0<<12 | 6<<5 | 5" },
	{ "stur x5, [x6, #1]", 0xF80010C5U, "STUR X: imm9 = 1: 0xf8000000 | 1<<12 | 6<<5 | 5" },
	{ "stur x5, [x6, #255]", 0xF80FF0C5U, "STUR X: imm9 = 255: 0xf8000000 | 255<<12 | 6<<5 | 5" },
	{ "ldur w5, [x6, #-256]", 0xB85000C5U, "LDUR W: imm9 = -256: 0xb8400000 | 256<<12 | 6<<5 | 5" },
	{ "ldur w5, [x6, #-8]", 0xB85F80C5U, "LDUR W: imm9 = -8: 0xb8400000 | 504<<12 | 6<<5 | 5" },
	{ "ldur w5, [x6, #-1]", 0xB85FF0C5U, "LDUR W: imm9 = -1: 0xb8400000 | 511<<12 | 6<<5 | 5" },
	{ "ldur w5, [x6, #0]", 0xB84000C5U, "LDUR W: imm9 = 0: 0xb8400000 | 0<<12 | 6<<5 | 5" },
	{ "ldur w5, [x6, #1]", 0xB84010C5U, "LDUR W: imm9 = 1: 0xb8400000 | 1<<12 | 6<<5 | 5" },
	{ "ldur w5, [x6, #255]", 0xB84FF0C5U, "LDUR W: imm9 = 255: 0xb8400000 | 255<<12 | 6<<5 | 5" },
	{ "stur w5, [x6, #-256]", 0xB81000C5U, "STUR W: imm9 = -256: 0xb8000000 | 256<<12 | 6<<5 | 5" },
	{ "stur w5, [x6, #-8]", 0xB81F80C5U, "STUR W: imm9 = -8: 0xb8000000 | 504<<12 | 6<<5 | 5" },
	{ "stur w5, [x6, #-1]", 0xB81FF0C5U, "STUR W: imm9 = -1: 0xb8000000 | 511<<12 | 6<<5 | 5" },
	{ "stur w5, [x6, #0]", 0xB80000C5U, "STUR W: imm9 = 0: 0xb8000000 | 0<<12 | 6<<5 | 5" },
	{ "stur w5, [x6, #1]", 0xB80010C5U, "STUR W: imm9 = 1: 0xb8000000 | 1<<12 | 6<<5 | 5" },
	{ "stur w5, [x6, #255]", 0xB80FF0C5U, "STUR W: imm9 = 255: 0xb8000000 | 255<<12 | 6<<5 | 5" },
	{ "ldur s5, [x6, #-256]", 0xBC5000C5U, "LDUR S: imm9 = -256: 0xbc400000 | 256<<12 | 6<<5 | 5" },
	{ "ldur s5, [x6, #-8]", 0xBC5F80C5U, "LDUR S: imm9 = -8: 0xbc400000 | 504<<12 | 6<<5 | 5" },
	{ "ldur s5, [x6, #-1]", 0xBC5FF0C5U, "LDUR S: imm9 = -1: 0xbc400000 | 511<<12 | 6<<5 | 5" },
	{ "ldur s5, [x6, #0]", 0xBC4000C5U, "LDUR S: imm9 = 0: 0xbc400000 | 0<<12 | 6<<5 | 5" },
	{ "ldur s5, [x6, #1]", 0xBC4010C5U, "LDUR S: imm9 = 1: 0xbc400000 | 1<<12 | 6<<5 | 5" },
	{ "ldur s5, [x6, #255]", 0xBC4FF0C5U, "LDUR S: imm9 = 255: 0xbc400000 | 255<<12 | 6<<5 | 5" },
	{ "stur s5, [x6, #-256]", 0xBC1000C5U, "STUR S: imm9 = -256: 0xbc000000 | 256<<12 | 6<<5 | 5" },
	{ "stur s5, [x6, #-8]", 0xBC1F80C5U, "STUR S: imm9 = -8: 0xbc000000 | 504<<12 | 6<<5 | 5" },
	{ "stur s5, [x6, #-1]", 0xBC1FF0C5U, "STUR S: imm9 = -1: 0xbc000000 | 511<<12 | 6<<5 | 5" },
	{ "stur s5, [x6, #0]", 0xBC0000C5U, "STUR S: imm9 = 0: 0xbc000000 | 0<<12 | 6<<5 | 5" },
	{ "stur s5, [x6, #1]", 0xBC0010C5U, "STUR S: imm9 = 1: 0xbc000000 | 1<<12 | 6<<5 | 5" },
	{ "stur s5, [x6, #255]", 0xBC0FF0C5U, "STUR S: imm9 = 255: 0xbc000000 | 255<<12 | 6<<5 | 5" },
	{ "ldur d5, [x6, #-256]", 0xFC5000C5U, "LDUR D: imm9 = -256: 0xfc400000 | 256<<12 | 6<<5 | 5" },
	{ "ldur d5, [x6, #-8]", 0xFC5F80C5U, "LDUR D: imm9 = -8: 0xfc400000 | 504<<12 | 6<<5 | 5" },
	{ "ldur d5, [x6, #-1]", 0xFC5FF0C5U, "LDUR D: imm9 = -1: 0xfc400000 | 511<<12 | 6<<5 | 5" },
	{ "ldur d5, [x6, #0]", 0xFC4000C5U, "LDUR D: imm9 = 0: 0xfc400000 | 0<<12 | 6<<5 | 5" },
	{ "ldur d5, [x6, #1]", 0xFC4010C5U, "LDUR D: imm9 = 1: 0xfc400000 | 1<<12 | 6<<5 | 5" },
	{ "ldur d5, [x6, #255]", 0xFC4FF0C5U, "LDUR D: imm9 = 255: 0xfc400000 | 255<<12 | 6<<5 | 5" },
	{ "stur d5, [x6, #-256]", 0xFC1000C5U, "STUR D: imm9 = -256: 0xfc000000 | 256<<12 | 6<<5 | 5" },
	{ "stur d5, [x6, #-8]", 0xFC1F80C5U, "STUR D: imm9 = -8: 0xfc000000 | 504<<12 | 6<<5 | 5" },
	{ "stur d5, [x6, #-1]", 0xFC1FF0C5U, "STUR D: imm9 = -1: 0xfc000000 | 511<<12 | 6<<5 | 5" },
	{ "stur d5, [x6, #0]", 0xFC0000C5U, "STUR D: imm9 = 0: 0xfc000000 | 0<<12 | 6<<5 | 5" },
	{ "stur d5, [x6, #1]", 0xFC0010C5U, "STUR D: imm9 = 1: 0xfc000000 | 1<<12 | 6<<5 | 5" },
	{ "stur d5, [x6, #255]", 0xFC0FF0C5U, "STUR D: imm9 = 255: 0xfc000000 | 255<<12 | 6<<5 | 5" },
	{ "ldur q5, [x6, #-256]", 0x3CD000C5U, "LDUR Q: imm9 = -256: 0x3cc00000 | 256<<12 | 6<<5 | 5" },
	{ "ldur q5, [x6, #-8]", 0x3CDF80C5U, "LDUR Q: imm9 = -8: 0x3cc00000 | 504<<12 | 6<<5 | 5" },
	{ "ldur q5, [x6, #-1]", 0x3CDFF0C5U, "LDUR Q: imm9 = -1: 0x3cc00000 | 511<<12 | 6<<5 | 5" },
	{ "ldur q5, [x6, #0]", 0x3CC000C5U, "LDUR Q: imm9 = 0: 0x3cc00000 | 0<<12 | 6<<5 | 5" },
	{ "ldur q5, [x6, #1]", 0x3CC010C5U, "LDUR Q: imm9 = 1: 0x3cc00000 | 1<<12 | 6<<5 | 5" },
	{ "ldur q5, [x6, #255]", 0x3CCFF0C5U, "LDUR Q: imm9 = 255: 0x3cc00000 | 255<<12 | 6<<5 | 5" },
	{ "stur q5, [x6, #-256]", 0x3C9000C5U, "STUR Q: imm9 = -256: 0x3c800000 | 256<<12 | 6<<5 | 5" },
	{ "stur q5, [x6, #-8]", 0x3C9F80C5U, "STUR Q: imm9 = -8: 0x3c800000 | 504<<12 | 6<<5 | 5" },
	{ "stur q5, [x6, #-1]", 0x3C9FF0C5U, "STUR Q: imm9 = -1: 0x3c800000 | 511<<12 | 6<<5 | 5" },
	{ "stur q5, [x6, #0]", 0x3C8000C5U, "STUR Q: imm9 = 0: 0x3c800000 | 0<<12 | 6<<5 | 5" },
	{ "stur q5, [x6, #1]", 0x3C8010C5U, "STUR Q: imm9 = 1: 0x3c800000 | 1<<12 | 6<<5 | 5" },
	{ "stur q5, [x6, #255]", 0x3C8FF0C5U, "STUR Q: imm9 = 255: 0x3c800000 | 255<<12 | 6<<5 | 5" },
	{ "ldurb w5, [x6, #-3]", 0x385FD0C5U, "LDURB imm9=-3: 0x38400000 | (-3&0x1FF)<<12 | 6<<5 | 5" },
	{ "sturb w5, [x6, #-3]", 0x381FD0C5U, "STURB imm9=-3: 0x38000000 | (-3&0x1FF)<<12 | 6<<5 | 5" },
	{ "ldurh w5, [x6, #-3]", 0x785FD0C5U, "LDURH imm9=-3: 0x78400000 | (-3&0x1FF)<<12 | 6<<5 | 5" },
	{ "sturh w5, [x6, #-3]", 0x781FD0C5U, "STURH imm9=-3: 0x78000000 | (-3&0x1FF)<<12 | 6<<5 | 5" },
	{ "ldursw x5, [x6, #-12]", 0xB89F40C5U, "LDURSW imm9=-12: 0xB8800000 | (-12&0x1FF)<<12 | 6<<5 | 5" },
	{ "ldr x5, [x6, x7]", 0xF86768C5U, "LDR X register offset, LSL (option 011), S=0: 0xf8606800 | 7<<16 | 6<<5 | 5" },
	{ "ldr x5, [x6, x7, lsl #3]", 0xF86778C5U, "LDR X register offset scaled: S=1: 0xf8606800 | 1<<12 | 7<<16 | 6<<5 | 5" },
	{ "ldr x5, [sp, x7]", 0xF8676BE5U, "LDR X with base sp: 0xf8606800 | 7<<16 | 31<<5 | 5" },
	{ "str x5, [x6, x7]", 0xF82768C5U, "STR X register offset, LSL (option 011), S=0: 0xf8206800 | 7<<16 | 6<<5 | 5" },
	{ "str x5, [x6, x7, lsl #3]", 0xF82778C5U, "STR X register offset scaled: S=1: 0xf8206800 | 1<<12 | 7<<16 | 6<<5 | 5" },
	{ "str x5, [sp, x7]", 0xF8276BE5U, "STR X with base sp: 0xf8206800 | 7<<16 | 31<<5 | 5" },
	{ "ldr w5, [x6, x7]", 0xB86768C5U, "LDR W register offset, LSL (option 011), S=0: 0xb8606800 | 7<<16 | 6<<5 | 5" },
	{ "ldr w5, [x6, x7, lsl #2]", 0xB86778C5U, "LDR W register offset scaled: S=1: 0xb8606800 | 1<<12 | 7<<16 | 6<<5 | 5" },
	{ "ldr w5, [sp, x7]", 0xB8676BE5U, "LDR W with base sp: 0xb8606800 | 7<<16 | 31<<5 | 5" },
	{ "str w5, [x6, x7]", 0xB82768C5U, "STR W register offset, LSL (option 011), S=0: 0xb8206800 | 7<<16 | 6<<5 | 5" },
	{ "str w5, [x6, x7, lsl #2]", 0xB82778C5U, "STR W register offset scaled: S=1: 0xb8206800 | 1<<12 | 7<<16 | 6<<5 | 5" },
	{ "str w5, [sp, x7]", 0xB8276BE5U, "STR W with base sp: 0xb8206800 | 7<<16 | 31<<5 | 5" },
	{ "ldr s5, [x6, x7]", 0xBC6768C5U, "LDR S register offset, LSL (option 011), S=0: 0xbc606800 | 7<<16 | 6<<5 | 5" },
	{ "ldr s5, [x6, x7, lsl #2]", 0xBC6778C5U, "LDR S register offset scaled: S=1: 0xbc606800 | 1<<12 | 7<<16 | 6<<5 | 5" },
	{ "ldr s5, [sp, x7]", 0xBC676BE5U, "LDR S with base sp: 0xbc606800 | 7<<16 | 31<<5 | 5" },
	{ "str s5, [x6, x7]", 0xBC2768C5U, "STR S register offset, LSL (option 011), S=0: 0xbc206800 | 7<<16 | 6<<5 | 5" },
	{ "str s5, [x6, x7, lsl #2]", 0xBC2778C5U, "STR S register offset scaled: S=1: 0xbc206800 | 1<<12 | 7<<16 | 6<<5 | 5" },
	{ "str s5, [sp, x7]", 0xBC276BE5U, "STR S with base sp: 0xbc206800 | 7<<16 | 31<<5 | 5" },
	{ "ldr d5, [x6, x7]", 0xFC6768C5U, "LDR D register offset, LSL (option 011), S=0: 0xfc606800 | 7<<16 | 6<<5 | 5" },
	{ "ldr d5, [x6, x7, lsl #3]", 0xFC6778C5U, "LDR D register offset scaled: S=1: 0xfc606800 | 1<<12 | 7<<16 | 6<<5 | 5" },
	{ "ldr d5, [sp, x7]", 0xFC676BE5U, "LDR D with base sp: 0xfc606800 | 7<<16 | 31<<5 | 5" },
	{ "str d5, [x6, x7]", 0xFC2768C5U, "STR D register offset, LSL (option 011), S=0: 0xfc206800 | 7<<16 | 6<<5 | 5" },
	{ "str d5, [x6, x7, lsl #3]", 0xFC2778C5U, "STR D register offset scaled: S=1: 0xfc206800 | 1<<12 | 7<<16 | 6<<5 | 5" },
	{ "str d5, [sp, x7]", 0xFC276BE5U, "STR D with base sp: 0xfc206800 | 7<<16 | 31<<5 | 5" },
	{ "ldr q5, [x6, x7]", 0x3CE768C5U, "LDR Q register offset, LSL (option 011), S=0: 0x3ce06800 | 7<<16 | 6<<5 | 5" },
	{ "ldr q5, [x6, x7, lsl #4]", 0x3CE778C5U, "LDR Q register offset scaled: S=1: 0x3ce06800 | 1<<12 | 7<<16 | 6<<5 | 5" },
	{ "ldr q5, [sp, x7]", 0x3CE76BE5U, "LDR Q with base sp: 0x3ce06800 | 7<<16 | 31<<5 | 5" },
	{ "str q5, [x6, x7]", 0x3CA768C5U, "STR Q register offset, LSL (option 011), S=0: 0x3ca06800 | 7<<16 | 6<<5 | 5" },
	{ "str q5, [x6, x7, lsl #4]", 0x3CA778C5U, "STR Q register offset scaled: S=1: 0x3ca06800 | 1<<12 | 7<<16 | 6<<5 | 5" },
	{ "str q5, [sp, x7]", 0x3CA76BE5U, "STR Q with base sp: 0x3ca06800 | 7<<16 | 31<<5 | 5" },
	{ "ldrb w5, [x6, x7]", 0x386768C5U, "LDRB register offset S=0: 0x38606800 | 7<<16 | 6<<5 | 5" },
	{ "strb w5, [x6, x7]", 0x382768C5U, "STRB register offset S=0: 0x38206800 | 7<<16 | 6<<5 | 5" },
	{ "ldrh w5, [x6, x7]", 0x786768C5U, "LDRH register offset S=0: 0x78606800 | 7<<16 | 6<<5 | 5" },
	{ "strh w5, [x6, x7]", 0x782768C5U, "STRH register offset S=0: 0x78206800 | 7<<16 | 6<<5 | 5" },
	{ "ldrb w5, [x6, x7, lsl #0]", 0x386778C5U, "LDRB register offset with an explicit lsl #0: S=1: 0x38606800 | 1<<12 | 7<<16 | 6<<5 | 5" },
	{ "ldrh w5, [x6, x7, lsl #1]", 0x786778C5U, "LDRH register offset scaled: S=1: 0x78606800 | 1<<12 | 7<<16 | 6<<5 | 5" },
	{ "ldrsw x5, [x6, x7]", 0xB8A768C5U, "LDRSW register offset S=0: 0xB8A06800 | 7<<16 | 6<<5 | 5" },
	{ "ldrsw x5, [x6, xzr, lsl #2]", 0xB8BF78C5U, "LDRSW register offset with the zero register as index: 0xB8A06800 | 1<<12 | 31<<16 | 6<<5 | 5" },
	{ "ldp x3, x4, [x9, #0]", 0xA9401123U, "LDP x signed offset: imm7 = 0/8: 0xa9400000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp x3, x4, [x9, #0]", 0xA9001123U, "STP x signed offset: 0xa9000000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp x3, x4, [sp, #0]!", 0xA9C013E3U, "LDP x pre-index: 0xa9c00000 | 0<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp x3, x4, [sp, #0]!", 0xA98013E3U, "STP x pre-index: 0xa9800000 | 0<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp x3, x4, [x9], #0", 0xA8C01123U, "LDP x post-index: 0xa8c00000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp x3, x4, [x9], #0", 0xA8801123U, "STP x post-index: 0xa8800000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp x3, x4, [x9, #8]", 0xA9409123U, "LDP x signed offset: imm7 = 8/8: 0xa9400000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp x3, x4, [x9, #8]", 0xA9009123U, "STP x signed offset: 0xa9000000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp x3, x4, [sp, #8]!", 0xA9C093E3U, "LDP x pre-index: 0xa9c00000 | 1<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp x3, x4, [sp, #8]!", 0xA98093E3U, "STP x pre-index: 0xa9800000 | 1<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp x3, x4, [x9], #8", 0xA8C09123U, "LDP x post-index: 0xa8c00000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp x3, x4, [x9], #8", 0xA8809123U, "STP x post-index: 0xa8800000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp x3, x4, [x9, #-8]", 0xA97F9123U, "LDP x signed offset: imm7 = -8/8: 0xa9400000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp x3, x4, [x9, #-8]", 0xA93F9123U, "STP x signed offset: 0xa9000000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp x3, x4, [sp, #-8]!", 0xA9FF93E3U, "LDP x pre-index: 0xa9c00000 | 127<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp x3, x4, [sp, #-8]!", 0xA9BF93E3U, "STP x pre-index: 0xa9800000 | 127<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp x3, x4, [x9], #-8", 0xA8FF9123U, "LDP x post-index: 0xa8c00000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp x3, x4, [x9], #-8", 0xA8BF9123U, "STP x post-index: 0xa8800000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp x3, x4, [x9, #504]", 0xA95F9123U, "LDP x signed offset: imm7 = 504/8: 0xa9400000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp x3, x4, [x9, #504]", 0xA91F9123U, "STP x signed offset: 0xa9000000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp x3, x4, [sp, #504]!", 0xA9DF93E3U, "LDP x pre-index: 0xa9c00000 | 63<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp x3, x4, [sp, #504]!", 0xA99F93E3U, "STP x pre-index: 0xa9800000 | 63<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp x3, x4, [x9], #504", 0xA8DF9123U, "LDP x post-index: 0xa8c00000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp x3, x4, [x9], #504", 0xA89F9123U, "STP x post-index: 0xa8800000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp x3, x4, [x9, #-512]", 0xA9601123U, "LDP x signed offset: imm7 = -512/8: 0xa9400000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp x3, x4, [x9, #-512]", 0xA9201123U, "STP x signed offset: 0xa9000000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp x3, x4, [sp, #-512]!", 0xA9E013E3U, "LDP x pre-index: 0xa9c00000 | 64<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp x3, x4, [sp, #-512]!", 0xA9A013E3U, "STP x pre-index: 0xa9800000 | 64<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp x3, x4, [x9], #-512", 0xA8E01123U, "LDP x post-index: 0xa8c00000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp x3, x4, [x9], #-512", 0xA8A01123U, "STP x post-index: 0xa8800000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp x3, x4, [x9]", 0xA9401123U, "LDP x with no offset: 0xa9400000 | 4<<10 | 9<<5 | 3" },
	{ "ldp w3, w4, [x9, #0]", 0x29401123U, "LDP w signed offset: imm7 = 0/4: 0x29400000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp w3, w4, [x9, #0]", 0x29001123U, "STP w signed offset: 0x29000000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp w3, w4, [sp, #0]!", 0x29C013E3U, "LDP w pre-index: 0x29c00000 | 0<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp w3, w4, [sp, #0]!", 0x298013E3U, "STP w pre-index: 0x29800000 | 0<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp w3, w4, [x9], #0", 0x28C01123U, "LDP w post-index: 0x28c00000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp w3, w4, [x9], #0", 0x28801123U, "STP w post-index: 0x28800000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp w3, w4, [x9, #4]", 0x29409123U, "LDP w signed offset: imm7 = 4/4: 0x29400000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp w3, w4, [x9, #4]", 0x29009123U, "STP w signed offset: 0x29000000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp w3, w4, [sp, #4]!", 0x29C093E3U, "LDP w pre-index: 0x29c00000 | 1<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp w3, w4, [sp, #4]!", 0x298093E3U, "STP w pre-index: 0x29800000 | 1<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp w3, w4, [x9], #4", 0x28C09123U, "LDP w post-index: 0x28c00000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp w3, w4, [x9], #4", 0x28809123U, "STP w post-index: 0x28800000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp w3, w4, [x9, #-4]", 0x297F9123U, "LDP w signed offset: imm7 = -4/4: 0x29400000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp w3, w4, [x9, #-4]", 0x293F9123U, "STP w signed offset: 0x29000000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp w3, w4, [sp, #-4]!", 0x29FF93E3U, "LDP w pre-index: 0x29c00000 | 127<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp w3, w4, [sp, #-4]!", 0x29BF93E3U, "STP w pre-index: 0x29800000 | 127<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp w3, w4, [x9], #-4", 0x28FF9123U, "LDP w post-index: 0x28c00000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp w3, w4, [x9], #-4", 0x28BF9123U, "STP w post-index: 0x28800000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp w3, w4, [x9, #252]", 0x295F9123U, "LDP w signed offset: imm7 = 252/4: 0x29400000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp w3, w4, [x9, #252]", 0x291F9123U, "STP w signed offset: 0x29000000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp w3, w4, [sp, #252]!", 0x29DF93E3U, "LDP w pre-index: 0x29c00000 | 63<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp w3, w4, [sp, #252]!", 0x299F93E3U, "STP w pre-index: 0x29800000 | 63<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp w3, w4, [x9], #252", 0x28DF9123U, "LDP w post-index: 0x28c00000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp w3, w4, [x9], #252", 0x289F9123U, "STP w post-index: 0x28800000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp w3, w4, [x9, #-256]", 0x29601123U, "LDP w signed offset: imm7 = -256/4: 0x29400000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp w3, w4, [x9, #-256]", 0x29201123U, "STP w signed offset: 0x29000000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp w3, w4, [sp, #-256]!", 0x29E013E3U, "LDP w pre-index: 0x29c00000 | 64<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp w3, w4, [sp, #-256]!", 0x29A013E3U, "STP w pre-index: 0x29800000 | 64<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp w3, w4, [x9], #-256", 0x28E01123U, "LDP w post-index: 0x28c00000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp w3, w4, [x9], #-256", 0x28A01123U, "STP w post-index: 0x28800000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp w3, w4, [x9]", 0x29401123U, "LDP w with no offset: 0x29400000 | 4<<10 | 9<<5 | 3" },
	{ "ldp s3, s4, [x9, #0]", 0x2D401123U, "LDP s signed offset: imm7 = 0/4: 0x2d400000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp s3, s4, [x9, #0]", 0x2D001123U, "STP s signed offset: 0x2d000000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp s3, s4, [sp, #0]!", 0x2DC013E3U, "LDP s pre-index: 0x2dc00000 | 0<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp s3, s4, [sp, #0]!", 0x2D8013E3U, "STP s pre-index: 0x2d800000 | 0<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp s3, s4, [x9], #0", 0x2CC01123U, "LDP s post-index: 0x2cc00000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp s3, s4, [x9], #0", 0x2C801123U, "STP s post-index: 0x2c800000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp s3, s4, [x9, #4]", 0x2D409123U, "LDP s signed offset: imm7 = 4/4: 0x2d400000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp s3, s4, [x9, #4]", 0x2D009123U, "STP s signed offset: 0x2d000000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp s3, s4, [sp, #4]!", 0x2DC093E3U, "LDP s pre-index: 0x2dc00000 | 1<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp s3, s4, [sp, #4]!", 0x2D8093E3U, "STP s pre-index: 0x2d800000 | 1<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp s3, s4, [x9], #4", 0x2CC09123U, "LDP s post-index: 0x2cc00000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp s3, s4, [x9], #4", 0x2C809123U, "STP s post-index: 0x2c800000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp s3, s4, [x9, #-4]", 0x2D7F9123U, "LDP s signed offset: imm7 = -4/4: 0x2d400000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp s3, s4, [x9, #-4]", 0x2D3F9123U, "STP s signed offset: 0x2d000000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp s3, s4, [sp, #-4]!", 0x2DFF93E3U, "LDP s pre-index: 0x2dc00000 | 127<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp s3, s4, [sp, #-4]!", 0x2DBF93E3U, "STP s pre-index: 0x2d800000 | 127<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp s3, s4, [x9], #-4", 0x2CFF9123U, "LDP s post-index: 0x2cc00000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp s3, s4, [x9], #-4", 0x2CBF9123U, "STP s post-index: 0x2c800000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp s3, s4, [x9, #252]", 0x2D5F9123U, "LDP s signed offset: imm7 = 252/4: 0x2d400000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp s3, s4, [x9, #252]", 0x2D1F9123U, "STP s signed offset: 0x2d000000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp s3, s4, [sp, #252]!", 0x2DDF93E3U, "LDP s pre-index: 0x2dc00000 | 63<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp s3, s4, [sp, #252]!", 0x2D9F93E3U, "STP s pre-index: 0x2d800000 | 63<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp s3, s4, [x9], #252", 0x2CDF9123U, "LDP s post-index: 0x2cc00000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp s3, s4, [x9], #252", 0x2C9F9123U, "STP s post-index: 0x2c800000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp s3, s4, [x9, #-256]", 0x2D601123U, "LDP s signed offset: imm7 = -256/4: 0x2d400000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp s3, s4, [x9, #-256]", 0x2D201123U, "STP s signed offset: 0x2d000000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp s3, s4, [sp, #-256]!", 0x2DE013E3U, "LDP s pre-index: 0x2dc00000 | 64<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp s3, s4, [sp, #-256]!", 0x2DA013E3U, "STP s pre-index: 0x2d800000 | 64<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp s3, s4, [x9], #-256", 0x2CE01123U, "LDP s post-index: 0x2cc00000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp s3, s4, [x9], #-256", 0x2CA01123U, "STP s post-index: 0x2c800000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp s3, s4, [x9]", 0x2D401123U, "LDP s with no offset: 0x2d400000 | 4<<10 | 9<<5 | 3" },
	{ "ldp d3, d4, [x9, #0]", 0x6D401123U, "LDP d signed offset: imm7 = 0/8: 0x6d400000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp d3, d4, [x9, #0]", 0x6D001123U, "STP d signed offset: 0x6d000000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp d3, d4, [sp, #0]!", 0x6DC013E3U, "LDP d pre-index: 0x6dc00000 | 0<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp d3, d4, [sp, #0]!", 0x6D8013E3U, "STP d pre-index: 0x6d800000 | 0<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp d3, d4, [x9], #0", 0x6CC01123U, "LDP d post-index: 0x6cc00000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp d3, d4, [x9], #0", 0x6C801123U, "STP d post-index: 0x6c800000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp d3, d4, [x9, #8]", 0x6D409123U, "LDP d signed offset: imm7 = 8/8: 0x6d400000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp d3, d4, [x9, #8]", 0x6D009123U, "STP d signed offset: 0x6d000000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp d3, d4, [sp, #8]!", 0x6DC093E3U, "LDP d pre-index: 0x6dc00000 | 1<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp d3, d4, [sp, #8]!", 0x6D8093E3U, "STP d pre-index: 0x6d800000 | 1<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp d3, d4, [x9], #8", 0x6CC09123U, "LDP d post-index: 0x6cc00000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp d3, d4, [x9], #8", 0x6C809123U, "STP d post-index: 0x6c800000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp d3, d4, [x9, #-8]", 0x6D7F9123U, "LDP d signed offset: imm7 = -8/8: 0x6d400000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp d3, d4, [x9, #-8]", 0x6D3F9123U, "STP d signed offset: 0x6d000000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp d3, d4, [sp, #-8]!", 0x6DFF93E3U, "LDP d pre-index: 0x6dc00000 | 127<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp d3, d4, [sp, #-8]!", 0x6DBF93E3U, "STP d pre-index: 0x6d800000 | 127<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp d3, d4, [x9], #-8", 0x6CFF9123U, "LDP d post-index: 0x6cc00000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp d3, d4, [x9], #-8", 0x6CBF9123U, "STP d post-index: 0x6c800000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp d3, d4, [x9, #504]", 0x6D5F9123U, "LDP d signed offset: imm7 = 504/8: 0x6d400000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp d3, d4, [x9, #504]", 0x6D1F9123U, "STP d signed offset: 0x6d000000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp d3, d4, [sp, #504]!", 0x6DDF93E3U, "LDP d pre-index: 0x6dc00000 | 63<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp d3, d4, [sp, #504]!", 0x6D9F93E3U, "STP d pre-index: 0x6d800000 | 63<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp d3, d4, [x9], #504", 0x6CDF9123U, "LDP d post-index: 0x6cc00000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp d3, d4, [x9], #504", 0x6C9F9123U, "STP d post-index: 0x6c800000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp d3, d4, [x9, #-512]", 0x6D601123U, "LDP d signed offset: imm7 = -512/8: 0x6d400000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp d3, d4, [x9, #-512]", 0x6D201123U, "STP d signed offset: 0x6d000000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp d3, d4, [sp, #-512]!", 0x6DE013E3U, "LDP d pre-index: 0x6dc00000 | 64<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp d3, d4, [sp, #-512]!", 0x6DA013E3U, "STP d pre-index: 0x6d800000 | 64<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp d3, d4, [x9], #-512", 0x6CE01123U, "LDP d post-index: 0x6cc00000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp d3, d4, [x9], #-512", 0x6CA01123U, "STP d post-index: 0x6c800000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp d3, d4, [x9]", 0x6D401123U, "LDP d with no offset: 0x6d400000 | 4<<10 | 9<<5 | 3" },
	{ "ldp q3, q4, [x9, #0]", 0xAD401123U, "LDP q signed offset: imm7 = 0/16: 0xad400000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp q3, q4, [x9, #0]", 0xAD001123U, "STP q signed offset: 0xad000000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp q3, q4, [sp, #0]!", 0xADC013E3U, "LDP q pre-index: 0xadc00000 | 0<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp q3, q4, [sp, #0]!", 0xAD8013E3U, "STP q pre-index: 0xad800000 | 0<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp q3, q4, [x9], #0", 0xACC01123U, "LDP q post-index: 0xacc00000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp q3, q4, [x9], #0", 0xAC801123U, "STP q post-index: 0xac800000 | 0<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp q3, q4, [x9, #16]", 0xAD409123U, "LDP q signed offset: imm7 = 16/16: 0xad400000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp q3, q4, [x9, #16]", 0xAD009123U, "STP q signed offset: 0xad000000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp q3, q4, [sp, #16]!", 0xADC093E3U, "LDP q pre-index: 0xadc00000 | 1<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp q3, q4, [sp, #16]!", 0xAD8093E3U, "STP q pre-index: 0xad800000 | 1<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp q3, q4, [x9], #16", 0xACC09123U, "LDP q post-index: 0xacc00000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp q3, q4, [x9], #16", 0xAC809123U, "STP q post-index: 0xac800000 | 1<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp q3, q4, [x9, #-16]", 0xAD7F9123U, "LDP q signed offset: imm7 = -16/16: 0xad400000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp q3, q4, [x9, #-16]", 0xAD3F9123U, "STP q signed offset: 0xad000000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp q3, q4, [sp, #-16]!", 0xADFF93E3U, "LDP q pre-index: 0xadc00000 | 127<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp q3, q4, [sp, #-16]!", 0xADBF93E3U, "STP q pre-index: 0xad800000 | 127<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp q3, q4, [x9], #-16", 0xACFF9123U, "LDP q post-index: 0xacc00000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp q3, q4, [x9], #-16", 0xACBF9123U, "STP q post-index: 0xac800000 | 127<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp q3, q4, [x9, #1008]", 0xAD5F9123U, "LDP q signed offset: imm7 = 1008/16: 0xad400000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp q3, q4, [x9, #1008]", 0xAD1F9123U, "STP q signed offset: 0xad000000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp q3, q4, [sp, #1008]!", 0xADDF93E3U, "LDP q pre-index: 0xadc00000 | 63<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp q3, q4, [sp, #1008]!", 0xAD9F93E3U, "STP q pre-index: 0xad800000 | 63<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp q3, q4, [x9], #1008", 0xACDF9123U, "LDP q post-index: 0xacc00000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp q3, q4, [x9], #1008", 0xAC9F9123U, "STP q post-index: 0xac800000 | 63<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp q3, q4, [x9, #-1024]", 0xAD601123U, "LDP q signed offset: imm7 = -1024/16: 0xad400000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp q3, q4, [x9, #-1024]", 0xAD201123U, "STP q signed offset: 0xad000000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp q3, q4, [sp, #-1024]!", 0xADE013E3U, "LDP q pre-index: 0xadc00000 | 64<<15 | 4<<10 | 31<<5 | 3" },
	{ "stp q3, q4, [sp, #-1024]!", 0xADA013E3U, "STP q pre-index: 0xad800000 | 64<<15 | 4<<10 | 31<<5 | 3" },
	{ "ldp q3, q4, [x9], #-1024", 0xACE01123U, "LDP q post-index: 0xacc00000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "stp q3, q4, [x9], #-1024", 0xACA01123U, "STP q post-index: 0xac800000 | 64<<15 | 4<<10 | 9<<5 | 3" },
	{ "ldp q3, q4, [x9]", 0xAD401123U, "LDP q with no offset: 0xad400000 | 4<<10 | 9<<5 | 3" },
	{ "ldr xzr, [sp, #8]!", 0xF8408FFFU, "LDR 64-bit pre-index: Rt = 31 is the zero register, Rn = 31 is the stack pointer: 0xF8400C00 | 8<<12 | 31<<5 | 31" },
	{ "str wzr, [sp], #4", 0xB80047FFU, "STR 32-bit post-index with Rt = 31 and Rn = 31: 0xB8000400 | 4<<12 | 31<<5 | 31" },
	{ "stp xzr, xzr, [sp, #-16]!", 0xA9BF7FFFU, "STP 64-bit pre-index with both registers zero and the base sp: 0xA9800000 | ((-2)&0x7F)<<15 | 31<<10 | 31<<5 | 31" },
	{ "ldp xzr, x1, [sp], #16", 0xA8C107FFU, "LDP 64-bit post-index with Rt = 31 and Rn = 31: 0xA8C00000 | 2<<15 | 1<<10 | 31<<5 | 31" },
	{ "ldrsb x1, [x2, #4095]", 0x39BFFC41U, "LDRSB 64-bit opc=10 unsigned offset: imm12 = 4095/1: 0x39800000 | 4095<<10 | 2<<5 | 1" },
	{ "ldrsb x1, [x2, #-256]!", 0x38900C41U, "LDRSB 64-bit opc=10 pre-index: imm9 = -256: 0x38800C00 | 256<<12 | 2<<5 | 1" },
	{ "ldrsb x1, [x2], #255", 0x388FF441U, "LDRSB 64-bit opc=10 post-index: imm9 = 255: 0x38800400 | 255<<12 | 2<<5 | 1" },
	{ "ldrsb x1, [x2, x3]", 0x38A36841U, "LDRSB 64-bit opc=10 register offset: option 011, S=0: 0x38A06800 | 3<<16 | 2<<5 | 1" },
	{ "ldrsb w1, [x2, #4095]", 0x39FFFC41U, "LDRSB 32-bit opc=11 unsigned offset: imm12 = 4095/1: 0x39C00000 | 4095<<10 | 2<<5 | 1" },
	{ "ldrsb w1, [x2, #-256]!", 0x38D00C41U, "LDRSB 32-bit opc=11 pre-index: imm9 = -256: 0x38C00C00 | 256<<12 | 2<<5 | 1" },
	{ "ldrsb w1, [x2], #255", 0x38CFF441U, "LDRSB 32-bit opc=11 post-index: imm9 = 255: 0x38C00400 | 255<<12 | 2<<5 | 1" },
	{ "ldrsb w1, [x2, x3]", 0x38E36841U, "LDRSB 32-bit opc=11 register offset: option 011, S=0: 0x38E06800 | 3<<16 | 2<<5 | 1" },
	{ "ldrsb x1, [sp]", 0x398003E1U, "LDRSB with base sp: 0x39800000 | 31<<5 | 1" },
	{ "ldrsh x1, [x2, #8190]", 0x79BFFC41U, "LDRSH 64-bit opc=10 unsigned offset: imm12 = 8190/2: 0x79800000 | 4095<<10 | 2<<5 | 1" },
	{ "ldrsh x1, [x2, #-256]!", 0x78900C41U, "LDRSH 64-bit opc=10 pre-index: imm9 = -256: 0x78800C00 | 256<<12 | 2<<5 | 1" },
	{ "ldrsh x1, [x2], #255", 0x788FF441U, "LDRSH 64-bit opc=10 post-index: imm9 = 255: 0x78800400 | 255<<12 | 2<<5 | 1" },
	{ "ldrsh x1, [x2, x3]", 0x78A36841U, "LDRSH 64-bit opc=10 register offset: option 011, S=0: 0x78A06800 | 3<<16 | 2<<5 | 1" },
	{ "ldrsh w1, [x2, #8190]", 0x79FFFC41U, "LDRSH 32-bit opc=11 unsigned offset: imm12 = 8190/2: 0x79C00000 | 4095<<10 | 2<<5 | 1" },
	{ "ldrsh w1, [x2, #-256]!", 0x78D00C41U, "LDRSH 32-bit opc=11 pre-index: imm9 = -256: 0x78C00C00 | 256<<12 | 2<<5 | 1" },
	{ "ldrsh w1, [x2], #255", 0x78CFF441U, "LDRSH 32-bit opc=11 post-index: imm9 = 255: 0x78C00400 | 255<<12 | 2<<5 | 1" },
	{ "ldrsh w1, [x2, x3]", 0x78E36841U, "LDRSH 32-bit opc=11 register offset: option 011, S=0: 0x78E06800 | 3<<16 | 2<<5 | 1" },
	{ "ldrsh x1, [sp]", 0x798003E1U, "LDRSH with base sp: 0x79800000 | 31<<5 | 1" },
	{ "ldrsh w1, [x2, x3, lsl #1]", 0x78E37841U, "LDRSH 32-bit register offset scaled: S=1: 0x78E06800 | 3<<16 | 1<<12 | 2<<5 | 1" },
	{ "ldrsb w1, [x2, x3, lsl #0]", 0x38E37841U, "LDRSB register offset with lsl #0 written: S=1: 0x38E06800 | 3<<16 | 1<<12 | 2<<5 | 1" },
	{ "ldursb w1, [x2, #-1]", 0x38DFF041U, "LDURSB 32-bit: imm9 = -1: 0x38C00000 | 511<<12 | 2<<5 | 1" },
	{ "ldursb x1, [x2, #255]", 0x388FF041U, "LDURSB 64-bit: imm9 = 255: 0x38800000 | 255<<12 | 2<<5 | 1" },
	{ "ldursh x1, [x2, #1]", 0x78801041U, "LDURSH 64-bit: imm9 = 1: 0x78800000 | 1<<12 | 2<<5 | 1" },
	{ "ldursh w1, [x2, #-256]", 0x78D00041U, "LDURSH 32-bit: imm9 = -256: 0x78C00000 | 256<<12 | 2<<5 | 1" },
	{ "prfm pldl1keep, [x1]", 0xF9800020U, "PRFM unsigned offset: prfop pld l1 keep = 0: 0xF9800000 | 1<<5 | 0" },
	{ "prfm pstl3strm, [x2, #64]", 0xF9802055U, "PRFM: pst=2<<3 | l3=2<<1 | strm=1 = 21, imm12 = 64/8: 0xF9800000 | 8<<10 | 2<<5 | 21" },
	{ "prfm plil2keep, [sp, #32760]", 0xF9BFFFEAU, "PRFM: pli=1<<3 | l2=1<<1 = 10, imm12 = 4095: 0xF9800000 | 4095<<10 | 31<<5 | 10" },
	{ "prfm #24, [x1]", 0xF9800038U, "PRFM with the operation as a number: 0xF9800000 | 1<<5 | 24" },
	{ "prfm pldl1keep, [x1, x2, lsl #3]", 0xF8A27820U, "PRFM register offset scaled by 8: S=1: 0xF8A06800 | 2<<16 | 1<<12 | 1<<5 | 0" },
	{ "prfm pldl2strm, [x1, x2]", 0xF8A26823U, "PRFM register offset: prfop 3: 0xF8A06800 | 2<<16 | 1<<5 | 3" },
	{ "prfum pldl2keep, [x3, #-8]", 0xF89F8062U, "PRFUM: imm9 = -8, prfop 2: 0xF8800000 | 504<<12 | 3<<5 | 2" },
	{ "ldnp x1, x2, [x3, #8]", 0xA8408861U, "LDNP 64-bit: imm7 = 8/8: 0xA8400000 | 1<<15 | 2<<10 | 3<<5 | 1" },
	{ "ldnp w1, w2, [x3, #-8]", 0x287F0861U, "LDNP 32-bit: imm7 = -8/4: 0x28400000 | 126<<15 | 2<<10 | 3<<5 | 1" },
	{ "ldnp s1, s2, [x3, #252]", 0x2C5F8861U, "LDNP single: imm7 = 252/4: 0x2C400000 | 63<<15 | 2<<10 | 3<<5 | 1" },
	{ "ldnp d1, d2, [sp, #-512]", 0x6C600BE1U, "LDNP double: imm7 = -512/8: 0x6C400000 | 64<<15 | 2<<10 | 31<<5 | 1" },
	{ "ldnp q1, q2, [x3, #32]", 0xAC410861U, "LDNP quad: imm7 = 32/16: 0xAC400000 | 2<<15 | 2<<10 | 3<<5 | 1" },
	{ "stnp x1, x2, [x3, #8]", 0xA8008861U, "STNP 64-bit: imm7 = 8/8: 0xA8000000 | 1<<15 | 2<<10 | 3<<5 | 1" },
	{ "stnp w1, w2, [x3, #-8]", 0x283F0861U, "STNP 32-bit: imm7 = -8/4: 0x28000000 | 126<<15 | 2<<10 | 3<<5 | 1" },
	{ "stnp s1, s2, [x3, #252]", 0x2C1F8861U, "STNP single: imm7 = 252/4: 0x2C000000 | 63<<15 | 2<<10 | 3<<5 | 1" },
	{ "stnp d1, d2, [sp, #-512]", 0x6C200BE1U, "STNP double: imm7 = -512/8: 0x6C000000 | 64<<15 | 2<<10 | 31<<5 | 1" },
	{ "stnp q1, q2, [x3, #32]", 0xAC010861U, "STNP quad: imm7 = 32/16: 0xAC000000 | 2<<15 | 2<<10 | 3<<5 | 1" },
	{ "ldpsw x1, x2, [x3, #8]", 0x69410861U, "LDPSW signed offset: imm7 = 8/4: 0x69400000 | 2<<15 | 2<<10 | 3<<5 | 1" },
	{ "ldpsw x1, x2, [x3, #-256]!", 0x69E00861U, "LDPSW pre-index: imm7 = -256/4: 0x69C00000 | 64<<15 | 2<<10 | 3<<5 | 1" },
	{ "ldpsw x1, x2, [sp], #252", 0x68DF8BE1U, "LDPSW post-index: imm7 = 252/4: 0x68C00000 | 63<<15 | 2<<10 | 31<<5 | 1" },
	{ "ldr b7, [x3, #5]", 0x3D401467U, "LDR b unsigned offset: 0x3d400000 | 5<<10 | 3<<5 | 7" },
	{ "ldr b7, [x3, #-1]!", 0x3C5FFC67U, "LDR b pre-index: imm9 = -1: 0x3c400c00 | 511<<12 | 3<<5 | 7" },
	{ "ldr b7, [x3], #1", 0x3C401467U, "LDR b post-index: 0x3c400400 | 1<<12 | 3<<5 | 7" },
	{ "ldr b7, [x3, x2]", 0x3C626867U, "LDR b register offset: 0x3c606800 | 2<<16 | 3<<5 | 7" },
	{ "ldur b7, [x3, #-1]", 0x3C5FF067U, "LDUR b: imm9 = -1: 0x3c400000 | 511<<12 | 3<<5 | 7" },
	{ "str b7, [x3, #4095]", 0x3D3FFC67U, "STR b unsigned offset: 0x3d000000 | 4095<<10 | 3<<5 | 7" },
	{ "str b7, [x3, #-256]!", 0x3C100C67U, "STR b pre-index: imm9 = -256: 0x3c000c00 | 256<<12 | 3<<5 | 7" },
	{ "str b7, [x3], #255", 0x3C0FF467U, "STR b post-index: 0x3c000400 | 255<<12 | 3<<5 | 7" },
	{ "str b7, [x3, x2]", 0x3C226867U, "STR b register offset: 0x3c206800 | 2<<16 | 3<<5 | 7" },
	{ "stur b7, [x3, #255]", 0x3C0FF067U, "STUR b: 0x3c000000 | 255<<12 | 3<<5 | 7" },
	{ "ldr h7, [x3, #6]", 0x7D400C67U, "LDR h unsigned offset: imm12 = 6/2: 0x7d400000 | 3<<10 | 3<<5 | 7" },
	{ "ldr h7, [x3, #2]!", 0x7C402C67U, "LDR h pre-index: 0x7c400c00 | 2<<12 | 3<<5 | 7" },
	{ "ldr h7, [x3], #-2", 0x7C5FE467U, "LDR h post-index: imm9 = -2: 0x7c400400 | 510<<12 | 3<<5 | 7" },
	{ "ldr h7, [x3, x2, lsl #1]", 0x7C627867U, "LDR h register offset scaled: 0x7c606800 | 1<<12 | 2<<16 | 3<<5 | 7" },
	{ "ldur h7, [x3, #3]", 0x7C403067U, "LDUR h: 0x7c400000 | 3<<12 | 3<<5 | 7" },
	{ "str h7, [x3, #8190]", 0x7D3FFC67U, "STR h unsigned offset: imm12 = 8190/2: 0x7d000000 | 4095<<10 | 3<<5 | 7" },
	{ "str h7, [x3, #-2]!", 0x7C1FEC67U, "STR h pre-index: imm9 = -2: 0x7c000c00 | 510<<12 | 3<<5 | 7" },
	{ "str h7, [x3], #2", 0x7C002467U, "STR h post-index: 0x7c000400 | 2<<12 | 3<<5 | 7" },
	{ "str h7, [x3, x2]", 0x7C226867U, "STR h register offset: 0x7c206800 | 2<<16 | 3<<5 | 7" },
	{ "stur h7, [x3, #-3]", 0x7C1FD067U, "STUR h: imm9 = -3: 0x7c000000 | 509<<12 | 3<<5 | 7" },

	/* The register offset with the extensions of the index, and the offsets that become the unscaled forms. */
	{ "ldr x0, [x1, #-8]", 0xF85F8020U, "LDR x of a negative offset is LDUR: 0xf8400000 | 504<<12 | 1<<5" },
	{ "ldr x0, [x1, #1]", 0xF8401020U, "LDR x of an unaligned offset is LDUR: 0xf8400000 | 1<<12 | 1<<5" },
	{ "ldr x0, [x1, #255]", 0xF84FF020U, "LDR x of 255 is LDUR: 0xf8400000 | 255<<12 | 1<<5" },
	{ "ldrsb w0, [x1, #-1]", 0x38DFF020U, "LDRSB w of -1 is LDURSB: 0x38c00000 | 511<<12 | 1<<5" },
	{ "ldr q0, [x1, #-16]", 0x3CDF0020U, "LDR q of -16 is LDUR: 0x3cc00000 | 496<<12 | 1<<5" },
	{ "ldr x0, [x1, w2, uxtw #3]", 0xF8625820U, "LDR x register offset uxtw: 0xf8600800 | 2<<16 | 2<<13 | 1<<12 | 1<<5" },
	{ "ldr x0, [x1, w2, uxtw]", 0xF8624820U, "LDR x register offset uxtw unscaled: 0xf8600800 | 2<<16 | 2<<13 | 1<<5" },
	{ "ldr x0, [x1, w2, sxtw #3]", 0xF862D820U, "LDR x register offset sxtw: 0xf8600800 | 2<<16 | 6<<13 | 1<<12 | 1<<5" },
	{ "ldr x0, [x1, x2, sxtx #3]", 0xF862F820U, "LDR x register offset sxtx: 0xf8600800 | 2<<16 | 7<<13 | 1<<12 | 1<<5" },
	{ "ldrb w0, [x1, w2, uxtw #0]", 0x38625820U, "LDRB with an amount written sets S: 0x38600800 | 2<<16 | 2<<13 | 1<<12 | 1<<5" },
	{ "ldrb w0, [x1, w2, uxtw]", 0x38624820U, "LDRB without an amount: 0x38600800 | 2<<16 | 2<<13 | 1<<5" },
	{ "ldr q0, [x1, w2, sxtw #4]", 0x3CE2D820U, "LDR q register offset sxtw: 0x3ce00800 | 2<<16 | 6<<13 | 1<<12 | 1<<5" },
	{ "str x0, [x1, #-8]", 0xF81F8020U, "STR x of a negative offset is STUR: 0xf8000000 | 504<<12 | 1<<5" },
	{ "ldrh w0, [x1, #1]", 0x78401020U, "LDRH of an unaligned offset is LDURH: 0x78400000 | 1<<12 | 1<<5" },
	{ "strb w0, [x1, #-1]", 0x381FF020U, "STRB of -1 is STURB: 0x38000000 | 511<<12 | 1<<5" },
	{ "strh w0, [x1, #-2]", 0x781FE020U, "STRH of -2 is STURH: 0x78000000 | 510<<12 | 1<<5" },
	{ "ldrsh w0, [x1, #1]", 0x78C01020U, "LDRSH w of an unaligned offset is LDURSH: 0x78c00000 | 1<<12 | 1<<5" },
	{ "ldrsw x0, [x1, #2]", 0xB8802020U, "LDRSW of an unaligned offset is LDURSW: 0xb8800000 | 2<<12 | 1<<5" },
	{ "ldrb w0, [x1, #-1]", 0x385FF020U, "LDRB of -1 is LDURB: 0x38400000 | 511<<12 | 1<<5" },
	{ "ldr w0, [x1, #2]", 0xB8402020U, "LDR w of an unaligned offset is LDUR: 0xb8400000 | 2<<12 | 1<<5" },

	/* LDTR and STTR: imm9 in bits 20:12, Rn 9:5, Rt 4:0. */
	{ "ldtr x0, [x1]", 0xF8400820U, "LDTR 64-bit: 0xF8400800 | 1<<5" },
	{ "ldtr w2, [x3, #-4]", 0xB85FC862U, "LDTR 32-bit of -4: 0xB8400800 | 0x1FC<<12 | 3<<5 | 2" },
	{ "sttr x4, [sp, #8]", 0xF8008BE4U, "STTR 64-bit with base sp: 0xF8000800 | 8<<12 | 31<<5 | 4" },
	{ "sttr w5, [x6]", 0xB80008C5U, "STTR 32-bit: 0xB8000800 | 6<<5 | 5" },
	{ "ldtrb w1, [x2, #1]", 0x38401841U, "LDTRB: 0x38400800 | 1<<12 | 2<<5 | 1" },
	{ "sttrb w1, [x2]", 0x38000841U, "STTRB: 0x38000800 | 2<<5 | 1" },
	{ "ldtrh w1, [x2, #2]", 0x78402841U, "LDTRH: 0x78400800 | 2<<12 | 2<<5 | 1" },
	{ "sttrh w1, [x2, #-256]", 0x78100841U, "STTRH of -256: 0x78000800 | 0x100<<12 | 2<<5 | 1" },
	{ "ldtrsb x1, [x2]", 0x38800841U, "LDTRSB 64-bit: opc 10" },
	{ "ldtrsb w1, [x2, #255]", 0x38CFF841U, "LDTRSB 32-bit of 255: 0x38C00800 | 255<<12 | 2<<5 | 1" },
	{ "ldtrsh x1, [x2]", 0x78800841U, "LDTRSH 64-bit" },
	{ "ldtrsh w1, [x2]", 0x78C00841U, "LDTRSH 32-bit" },
	{ "ldtrsw x1, [x2, #4]", 0xB8804841U, "LDTRSW: 0xB8800800 | 4<<12 | 2<<5 | 1" }
};

/*
 * Branches, compare-and-branch, register branches, ADR and ADRP: the targets here are labels of the same text.
 */
static const struct a64_vector branch_vectors[] = {
	{ "b 1f", 0x14000001U, "B: offset +4 is imm26=1: 0x14000000 | 1" },
	{ "bl 1f", 0x94000001U, "BL: offset +4: 0x94000000 | 1" },
	{ "b.eq 1f", 0x54000020U, "B.cond EQ: 0x54000000 | 1<<5 | 0" },
	{ "b.eq 1f", 0x54000020U, "B.cond cond=eq (0): 0x54000000 | 1<<5 | 0" },
	{ "b.ne 1f", 0x54000021U, "B.cond cond=ne (1): 0x54000000 | 1<<5 | 1" },
	{ "b.cs 1f", 0x54000022U, "B.cond cond=cs (2): 0x54000000 | 1<<5 | 2" },
	{ "b.hs 1f", 0x54000022U, "B.cond cond=hs (2): 0x54000000 | 1<<5 | 2" },
	{ "b.cc 1f", 0x54000023U, "B.cond cond=cc (3): 0x54000000 | 1<<5 | 3" },
	{ "b.lo 1f", 0x54000023U, "B.cond cond=lo (3): 0x54000000 | 1<<5 | 3" },
	{ "b.mi 1f", 0x54000024U, "B.cond cond=mi (4): 0x54000000 | 1<<5 | 4" },
	{ "b.pl 1f", 0x54000025U, "B.cond cond=pl (5): 0x54000000 | 1<<5 | 5" },
	{ "b.vs 1f", 0x54000026U, "B.cond cond=vs (6): 0x54000000 | 1<<5 | 6" },
	{ "b.vc 1f", 0x54000027U, "B.cond cond=vc (7): 0x54000000 | 1<<5 | 7" },
	{ "b.hi 1f", 0x54000028U, "B.cond cond=hi (8): 0x54000000 | 1<<5 | 8" },
	{ "b.ls 1f", 0x54000029U, "B.cond cond=ls (9): 0x54000000 | 1<<5 | 9" },
	{ "b.ge 1f", 0x5400002AU, "B.cond cond=ge (10): 0x54000000 | 1<<5 | 10" },
	{ "b.lt 1f", 0x5400002BU, "B.cond cond=lt (11): 0x54000000 | 1<<5 | 11" },
	{ "b.gt 1f", 0x5400002CU, "B.cond cond=gt (12): 0x54000000 | 1<<5 | 12" },
	{ "b.le 1f", 0x5400002DU, "B.cond cond=le (13): 0x54000000 | 1<<5 | 13" },
	{ "b.al 1f", 0x5400002EU, "B.cond AL: 0x54000000 | 1<<5 | 14" },
	{ "beq 1f", 0x54000020U, "B.cond EQ without the dot" },
	{ "bne 1f", 0x54000021U, "B.cond NE without the dot" },
	{ "bhs 1f", 0x54000022U, "B.cond HS without the dot" },
	{ "bcc 1f", 0x54000023U, "B.cond CC without the dot" },
	{ "bls 1f", 0x54000029U, "B.cond LS without the dot, which begins like BL" },
	{ "blt 1f", 0x5400002BU, "B.cond LT without the dot, which begins like BL" },
	{ "bgt 1f", 0x5400002CU, "B.cond GT without the dot" },
	{ ".inst 0xD503201F", 0xD503201FU, "NOP as a number" },
	{ ".inst 0x08A07C41 + 0x40000000 + 0x408000", 0x48E0FC41U, "a sum: CASALH w0, w1, [x2]" },
	{ ".inst -0x80000000", 0x80000000U, "the least number of 32 bits" },
	{ "cbz x3, 1f", 0xB4000023U, "CBZ 64-bit: imm19=1: 0xb4000000 | 1<<5 | 3" },
	{ "cbz w3, 1f", 0x34000023U, "CBZ 32-bit: imm19=1: 0x34000000 | 1<<5 | 3" },
	{ "cbz xzr, 1f", 0xB400003FU, "CBZ with the zero register: 0xb4000000 | 1<<5 | 31" },
	{ "cbnz x3, 1f", 0xB5000023U, "CBNZ 64-bit: imm19=1: 0xb5000000 | 1<<5 | 3" },
	{ "cbnz w3, 1f", 0x35000023U, "CBNZ 32-bit: imm19=1: 0x35000000 | 1<<5 | 3" },
	{ "cbnz xzr, 1f", 0xB500003FU, "CBNZ with the zero register: 0xb5000000 | 1<<5 | 31" },
	{ "tbz w3, #5, 1f", 0x36280023U, "TBZ bit 5: imm14=1: 0x36000000 | 5<<19 | 1<<5 | 3" },
	{ "tbz x3, #0, 1f", 0x36000023U, "TBZ bit 0: 0x36000000 | 1<<5 | 3" },
	{ "tbnz x3, #40, 1f", 0xB7400023U, "TBNZ bit 40: b5=1, b40=8: 1<<31 | 0x37000000 | 8<<19 | 1<<5 | 3" },
	{ "tbnz w3, #31, 1f", 0x37F80023U, "TBNZ bit 31 of a W register: 0x37000000 | 31<<19 | 1<<5 | 3" },
	{ "tbnz x5, #31, 1f", 0x37F80025U, "TBNZ bit 31 of an X register: b5=0: 0x37000000 | 31<<19 | 1<<5 | 5" },
	{ "tbz xzr, #63, 1f", 0xB6F8003FU, "TBZ bit 63 of the zero register: 1<<31 | 0x36000000 | 31<<19 | 1<<5 | 31" },
	{ "tbz x3, 7, 1f", 0x36380023U, "TBZ with the bit number written without '#': 0x36000000 | 7<<19 | 1<<5 | 3" },
	{ "br x0", 0xD61F0000U, "BR Rn=0: 0xD61F0000 | 0<<5" },
	{ "blr x0", 0xD63F0000U, "BLR Rn=0: 0xD63F0000 | 0<<5" },
	{ "ret x0", 0xD65F0000U, "RET Rn=0: 0xD65F0000 | 0<<5" },
	{ "br x1", 0xD61F0020U, "BR Rn=1: 0xD61F0000 | 1<<5" },
	{ "blr x1", 0xD63F0020U, "BLR Rn=1: 0xD63F0000 | 1<<5" },
	{ "ret x1", 0xD65F0020U, "RET Rn=1: 0xD65F0000 | 1<<5" },
	{ "br x16", 0xD61F0200U, "BR Rn=16: 0xD61F0000 | 16<<5" },
	{ "blr x16", 0xD63F0200U, "BLR Rn=16: 0xD63F0000 | 16<<5" },
	{ "ret x16", 0xD65F0200U, "RET Rn=16: 0xD65F0000 | 16<<5" },
	{ "br x30", 0xD61F03C0U, "BR Rn=30: 0xD61F0000 | 30<<5" },
	{ "blr x30", 0xD63F03C0U, "BLR Rn=30: 0xD63F0000 | 30<<5" },
	{ "ret x30", 0xD65F03C0U, "RET Rn=30: 0xD65F0000 | 30<<5" },
	{ "ret", 0xD65F03C0U, "RET defaults to x30: 0xD65F0000 | 30<<5" },
	{ "adr x3, 1f", 0x10000023U, "ADR: offset +4: immlo=0, immhi=1: 0x10000000 | 0<<29 | 1<<5 | 3" }
};

/*
 * Scalar floating-point moves, arithmetic, compare and conversions.
 */
static const struct a64_vector fp_vectors[] = {
	{ "fmov s1, s2", 0x1E204041U, "FMOV single register: 0x1E204000 | 2<<5 | 1" },
	{ "fmov d1, d2", 0x1E604041U, "FMOV double register: 0x1E604000 | 2<<5 | 1" },
	{ "fmov s1, w2", 0x1E270041U, "FMOV single from general: sf=0 ftype=00 rmode=00 opcode=111: 0x1E270000 | 2<<5 | 1" },
	{ "fmov w1, s2", 0x1E260041U, "FMOV general from single: opcode=110: 0x1E260000 | 2<<5 | 1" },
	{ "fmov d1, x2", 0x9E670041U, "FMOV double from general: sf=1 ftype=01: 0x9E670000 | 2<<5 | 1" },
	{ "fmov x1, d2", 0x9E660041U, "FMOV general from double: 0x9E660000 | 2<<5 | 1" },
	{ "fmov s1, wzr", 0x1E2703E1U, "FMOV single from the zero register: 0x1E270000 | 31<<5 | 1" },
	{ "fmov d1, xzr", 0x9E6703E1U, "FMOV double from the zero register: 0x9E670000 | 31<<5 | 1" },
	{ "fmul s1, s2, s3", 0x1E230841U, "FMUL single: ftype=00 opcode 0x0: 0x1E200000 | 2048 | 3<<16 | 2<<5 | 1" },
	{ "fmul d1, d2, d3", 0x1E630841U, "FMUL double: ftype=01: 0x1E600000 | 2048 | 3<<16 | 2<<5 | 1" },
	{ "fdiv s1, s2, s3", 0x1E231841U, "FDIV single: ftype=00 opcode 0x1: 0x1E200000 | 6144 | 3<<16 | 2<<5 | 1" },
	{ "fdiv d1, d2, d3", 0x1E631841U, "FDIV double: ftype=01: 0x1E600000 | 6144 | 3<<16 | 2<<5 | 1" },
	{ "fadd s1, s2, s3", 0x1E232841U, "FADD single: ftype=00 opcode 0x2: 0x1E200000 | 10240 | 3<<16 | 2<<5 | 1" },
	{ "fadd d1, d2, d3", 0x1E632841U, "FADD double: ftype=01: 0x1E600000 | 10240 | 3<<16 | 2<<5 | 1" },
	{ "fsub s1, s2, s3", 0x1E233841U, "FSUB single: ftype=00 opcode 0x3: 0x1E200000 | 14336 | 3<<16 | 2<<5 | 1" },
	{ "fsub d1, d2, d3", 0x1E633841U, "FSUB double: ftype=01: 0x1E600000 | 14336 | 3<<16 | 2<<5 | 1" },
	{ "fneg s1, s2", 0x1E214041U, "FNEG single: opcode=000010: 0x1E214000 | 2<<5 | 1" },
	{ "fneg d1, d2", 0x1E614041U, "FNEG double: 0x1E614000 | 2<<5 | 1" },
	{ "fcmp s1, s2", 0x1E222020U, "FCMP single, no zero comparison: 0x1E202000 | 2<<16 | 1<<5" },
	{ "fcmp d1, d2", 0x1E622020U, "FCMP double: 0x1E602000 | 2<<16 | 1<<5" },
	{ "scvtf s1, w2", 0x1E220041U, "SCVTF single from 32-bit: sf=0 ftype=00 rmode=00: 0x1E000000 | 2228224 | 2<<5 | 1" },
	{ "scvtf s1, x2", 0x9E220041U, "SCVTF single from 64-bit: sf=1: 0x9E000000 | 2228224 | 2<<5 | 1" },
	{ "scvtf d1, w2", 0x1E620041U, "SCVTF double from 32-bit: ftype=01: 0x1E400000 | 2228224 | 2<<5 | 1" },
	{ "scvtf d1, x2", 0x9E620041U, "SCVTF double from 64-bit: 0x9E400000 | 2228224 | 2<<5 | 1" },
	{ "ucvtf s1, w2", 0x1E230041U, "UCVTF single from 32-bit: sf=0 ftype=00 rmode=00: 0x1E000000 | 2293760 | 2<<5 | 1" },
	{ "ucvtf s1, x2", 0x9E230041U, "UCVTF single from 64-bit: sf=1: 0x9E000000 | 2293760 | 2<<5 | 1" },
	{ "ucvtf d1, w2", 0x1E630041U, "UCVTF double from 32-bit: ftype=01: 0x1E400000 | 2293760 | 2<<5 | 1" },
	{ "ucvtf d1, x2", 0x9E630041U, "UCVTF double from 64-bit: 0x9E400000 | 2293760 | 2<<5 | 1" },
	{ "fcvtzs w1, s2", 0x1E380041U, "FCVTZS 32-bit from single: rmode=11: 0x1E000000 | 3670016 | 2<<5 | 1" },
	{ "fcvtzs x1, s2", 0x9E380041U, "FCVTZS 64-bit from single: 0x9E000000 | 3670016 | 2<<5 | 1" },
	{ "fcvtzs w1, d2", 0x1E780041U, "FCVTZS 32-bit from double: 0x1E400000 | 3670016 | 2<<5 | 1" },
	{ "fcvtzs x1, d2", 0x9E780041U, "FCVTZS 64-bit from double: 0x9E400000 | 3670016 | 2<<5 | 1" },
	{ "fcvtzu w1, s2", 0x1E390041U, "FCVTZU 32-bit from single: rmode=11: 0x1E000000 | 3735552 | 2<<5 | 1" },
	{ "fcvtzu x1, s2", 0x9E390041U, "FCVTZU 64-bit from single: 0x9E000000 | 3735552 | 2<<5 | 1" },
	{ "fcvtzu w1, d2", 0x1E790041U, "FCVTZU 32-bit from double: 0x1E400000 | 3735552 | 2<<5 | 1" },
	{ "fcvtzu x1, d2", 0x9E790041U, "FCVTZU 64-bit from double: 0x9E400000 | 3735552 | 2<<5 | 1" },
	{ "fcvt d1, s2", 0x1E22C041U, "FCVT double from single: opcode=000101: 0x1E22C000 | 2<<5 | 1" },
	{ "fcvt s1, d2", 0x1E624041U, "FCVT single from double: ftype=01 opcode=000100: 0x1E624000 | 2<<5 | 1" },
	{ "fmadd s1, s2, s3, s4", 0x1F031041U, "FMADD single: ftype=00, Ra in 14:10: 0x1F000000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "fmadd d1, d2, d3, d4", 0x1F431041U, "FMADD double: ftype=01: 0x1F400000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "fmsub s1, s2, s3, s4", 0x1F039041U, "FMSUB single: ftype=00, Ra in 14:10: 0x1F008000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "fmsub d1, d2, d3, d4", 0x1F439041U, "FMSUB double: ftype=01: 0x1F408000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "fnmadd s1, s2, s3, s4", 0x1F231041U, "FNMADD single: ftype=00, Ra in 14:10: 0x1F200000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "fnmadd d1, d2, d3, d4", 0x1F631041U, "FNMADD double: ftype=01: 0x1F600000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "fnmsub s1, s2, s3, s4", 0x1F239041U, "FNMSUB single: ftype=00, Ra in 14:10: 0x1F208000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "fnmsub d1, d2, d3, d4", 0x1F639041U, "FNMSUB double: ftype=01: 0x1F608000 | 3<<16 | 4<<10 | 2<<5 | 1" },
	{ "fabs s1, s2", 0x1E20C041U, "FABS single: opcode=1 in 20:15: 0x1E20C000 | 2<<5 | 1" },
	{ "fabs d1, d2", 0x1E60C041U, "FABS double: ftype=01: 0x1E60C000 | 2<<5 | 1" },
	{ "fsqrt s1, s2", 0x1E21C041U, "FSQRT single: opcode=3 in 20:15: 0x1E21C000 | 2<<5 | 1" },
	{ "fsqrt d1, d2", 0x1E61C041U, "FSQRT double: ftype=01: 0x1E61C000 | 2<<5 | 1" },
	{ "frintn s1, s2", 0x1E244041U, "FRINTN single: opcode=8 in 20:15: 0x1E244000 | 2<<5 | 1" },
	{ "frintn d1, d2", 0x1E644041U, "FRINTN double: ftype=01: 0x1E644000 | 2<<5 | 1" },
	{ "frintp s1, s2", 0x1E24C041U, "FRINTP single: opcode=9 in 20:15: 0x1E24C000 | 2<<5 | 1" },
	{ "frintp d1, d2", 0x1E64C041U, "FRINTP double: ftype=01: 0x1E64C000 | 2<<5 | 1" },
	{ "frintm s1, s2", 0x1E254041U, "FRINTM single: opcode=10 in 20:15: 0x1E254000 | 2<<5 | 1" },
	{ "frintm d1, d2", 0x1E654041U, "FRINTM double: ftype=01: 0x1E654000 | 2<<5 | 1" },
	{ "frintz s1, s2", 0x1E25C041U, "FRINTZ single: opcode=11 in 20:15: 0x1E25C000 | 2<<5 | 1" },
	{ "frintz d1, d2", 0x1E65C041U, "FRINTZ double: ftype=01: 0x1E65C000 | 2<<5 | 1" },
	{ "frinta s1, s2", 0x1E264041U, "FRINTA single: opcode=12 in 20:15: 0x1E264000 | 2<<5 | 1" },
	{ "frinta d1, d2", 0x1E664041U, "FRINTA double: ftype=01: 0x1E664000 | 2<<5 | 1" },
	{ "frintx s1, s2", 0x1E274041U, "FRINTX single: opcode=14 in 20:15: 0x1E274000 | 2<<5 | 1" },
	{ "frintx d1, d2", 0x1E674041U, "FRINTX double: ftype=01: 0x1E674000 | 2<<5 | 1" },
	{ "frinti s1, s2", 0x1E27C041U, "FRINTI single: opcode=15 in 20:15: 0x1E27C000 | 2<<5 | 1" },
	{ "frinti d1, d2", 0x1E67C041U, "FRINTI double: ftype=01: 0x1E67C000 | 2<<5 | 1" },
	{ "fmax s1, s2, s3", 0x1E234841U, "FMAX single: opcode=4 in 15:12: 0x1E204800 | 3<<16 | 2<<5 | 1" },
	{ "fmax d1, d2, d3", 0x1E634841U, "FMAX double: ftype=01: 0x1E604800 | 3<<16 | 2<<5 | 1" },
	{ "fmin s1, s2, s3", 0x1E235841U, "FMIN single: opcode=5 in 15:12: 0x1E205800 | 3<<16 | 2<<5 | 1" },
	{ "fmin d1, d2, d3", 0x1E635841U, "FMIN double: ftype=01: 0x1E605800 | 3<<16 | 2<<5 | 1" },
	{ "fmaxnm s1, s2, s3", 0x1E236841U, "FMAXNM single: opcode=6 in 15:12: 0x1E206800 | 3<<16 | 2<<5 | 1" },
	{ "fmaxnm d1, d2, d3", 0x1E636841U, "FMAXNM double: ftype=01: 0x1E606800 | 3<<16 | 2<<5 | 1" },
	{ "fminnm s1, s2, s3", 0x1E237841U, "FMINNM single: opcode=7 in 15:12: 0x1E207800 | 3<<16 | 2<<5 | 1" },
	{ "fminnm d1, d2, d3", 0x1E637841U, "FMINNM double: ftype=01: 0x1E607800 | 3<<16 | 2<<5 | 1" },
	{ "fnmul s1, s2, s3", 0x1E238841U, "FNMUL single: opcode=8 in 15:12: 0x1E208800 | 3<<16 | 2<<5 | 1" },
	{ "fnmul d1, d2, d3", 0x1E638841U, "FNMUL double: ftype=01: 0x1E608800 | 3<<16 | 2<<5 | 1" },
	{ "fcsel s1, s2, s3, eq", 0x1E230C41U, "FCSEL single: cond eq=0: 0x1E200C00 | 3<<16 | 0<<12 | 2<<5 | 1" },
	{ "fcsel d1, d2, d3, al", 0x1E63EC41U, "FCSEL double: cond al=14: 0x1E600C00 | 3<<16 | 14<<12 | 2<<5 | 1" },
	{ "fccmp s1, s2, #4, eq", 0x1E220424U, "FCCMP single: nzcv=4: 0x1E200400 | 2<<16 | 0<<12 | 1<<5 | 4" },
	{ "fccmp d1, d2, #15, le", 0x1E62D42FU, "FCCMP double: le=13, nzcv=15: 0x1E600400 | 2<<16 | 13<<12 | 1<<5 | 15" },
	{ "fccmpe s1, s2, #0, ne", 0x1E221430U, "FCCMPE single: op=1 in bit 4: 0x1E200410 | 2<<16 | 1<<12 | 1<<5 | 0" },
	{ "fccmpe d1, d2, #0, ne", 0x1E621430U, "FCCMPE double: 0x1E600410 | 2<<16 | 1<<12 | 1<<5 | 0" },
	{ "fcmpe s1, s2", 0x1E222030U, "FCMPE single: opc=10 (signaling): 0x1E202010 | 2<<16 | 1<<5" },
	{ "fcmpe d1, d2", 0x1E622030U, "FCMPE double: 0x1E602010 | 2<<16 | 1<<5" },

	/* Floating-point immediates: imm8 (bits 20:13) is the sign, the exponent (-3..0 as 1xx, 1..4 as 0xx) and 4 fraction bits. */
	{ "fmov s0, #1.0", 0x1E2E1000U, "FMOV single immediate 1.0: imm8 = 0x70: 0x1e201000 | 0x70<<13" },
	{ "fmov s3, #-2.5", 0x1E309003U, "FMOV single -2.5 = -20/16 * 2: imm8 = 0x84: 0x1e201000 | 0x84<<13 | 3" },
	{ "fmov d0, #-31.0", 0x1E77F000U, "FMOV double -31 = -31/16 * 16: imm8 = 0xbf: 0x1e601000 | 0xbf<<13" },
	{ "fmov d0, #0.12500000", 0x1E681000U, "FMOV double 0.125 = 16/16 * 2^-3: imm8 = 0x40" },
	{ "fmov d0, #1.0e+01", 0x1E649000U, "FMOV double 10 = 20/16 * 8: imm8 = 0x24" },
	{ "fmov d0, #2", 0x1E601000U, "FMOV double of the integer 2: imm8 = 0x00" },
	{ "fmov d5, #-1", 0x1E7E1005U, "FMOV double of the integer -1: imm8 = 0xf0: 0x1e601000 | 0xf0<<13 | 5" },
	{ "fcmp s0, #0.0", 0x1E202008U, "FCMP single with zero: opcode2 = 01000" },
	{ "fcmp d1, #0.0", 0x1E602028U, "FCMP double with zero: 0x1e602008 | 1<<5" },
	{ "fcmpe s2, #0.0", 0x1E202058U, "FCMPE single with zero: 0x1e202018 | 2<<5" },
	{ "fcmpe d0, #0.0", 0x1E602018U, "FCMPE double with zero: opcode2 = 11000" },

	/* Fixed-point conversions: the scale field (bits 15:10) is 64 minus the number of fraction bits. */
	{ "scvtf s0, w1, #4", 0x1E02F020U, "SCVTF fixed single of W: 0x1e020000 | 60<<10 | 1<<5" },
	{ "scvtf s3, x2, #1", 0x9E02FC43U, "SCVTF fixed single of X: 0x9e020000 | 63<<10 | 2<<5 | 3" },
	{ "scvtf d3, w2, #32", 0x1E428043U, "SCVTF fixed double of W: 0x1e420000 | 32<<10 | 2<<5 | 3" },
	{ "scvtf d0, x1, #64", 0x9E420020U, "SCVTF fixed double of X: 0x9e420000 | 0<<10 | 1<<5" },
	{ "ucvtf s3, w2, #16", 0x1E03C043U, "UCVTF fixed single of W: 0x1e030000 | 48<<10 | 2<<5 | 3" },
	{ "ucvtf s3, x2, #33", 0x9E037C43U, "UCVTF fixed single of X: 0x9e030000 | 31<<10 | 2<<5 | 3" },
	{ "ucvtf d3, w2, #1", 0x1E43FC43U, "UCVTF fixed double of W: 0x1e430000 | 63<<10 | 2<<5 | 3" },
	{ "ucvtf d3, x2, #52", 0x9E433043U, "UCVTF fixed double of X: 0x9e430000 | 12<<10 | 2<<5 | 3" },
	{ "fcvtzs w3, s2, #8", 0x1E18E043U, "FCVTZS fixed W of single: 0x1e180000 | 56<<10 | 2<<5 | 3" },
	{ "fcvtzs x3, s2, #8", 0x9E18E043U, "FCVTZS fixed X of single: 0x9e180000 | 56<<10 | 2<<5 | 3" },
	{ "fcvtzs w3, d2, #31", 0x1E588443U, "FCVTZS fixed W of double: 0x1e580000 | 33<<10 | 2<<5 | 3" },
	{ "fcvtzs x3, d2, #63", 0x9E580443U, "FCVTZS fixed X of double: 0x9e580000 | 1<<10 | 2<<5 | 3" },
	{ "fcvtzu w3, s2, #32", 0x1E198043U, "FCVTZU fixed W of single: 0x1e190000 | 32<<10 | 2<<5 | 3" },
	{ "fcvtzu x3, s2, #2", 0x9E19F843U, "FCVTZU fixed X of single: 0x9e190000 | 62<<10 | 2<<5 | 3" },
	{ "fcvtzu w3, d2, #24", 0x1E59A043U, "FCVTZU fixed W of double: 0x1e590000 | 40<<10 | 2<<5 | 3" },
	{ "fcvtzu x0, d1, #64", 0x9E590020U, "FCVTZU fixed X of double: 0x9e590000 | 0<<10 | 1<<5" },

	/* Conversions to an integer with a rounding: rmode (bits 20:19) and opcode (bits 18:16); Rn = 2, Rd = 3. */
	{ "fcvtns w3, s2", 0x1E200043U, "FCVTNS W of single: rmode 00, opcode 000" },
	{ "fcvtns x3, s2", 0x9E200043U, "FCVTNS X of single" },
	{ "fcvtns w3, d2", 0x1E600043U, "FCVTNS W of double" },
	{ "fcvtns x3, d2", 0x9E600043U, "FCVTNS X of double" },
	{ "fcvtnu w3, s2", 0x1E210043U, "FCVTNU W of single: opcode 001" },
	{ "fcvtnu x3, s2", 0x9E210043U, "FCVTNU X of single" },
	{ "fcvtnu w3, d2", 0x1E610043U, "FCVTNU W of double" },
	{ "fcvtnu x3, d2", 0x9E610043U, "FCVTNU X of double" },
	{ "fcvtps w3, s2", 0x1E280043U, "FCVTPS W of single: rmode 01" },
	{ "fcvtps x3, s2", 0x9E280043U, "FCVTPS X of single" },
	{ "fcvtps w3, d2", 0x1E680043U, "FCVTPS W of double" },
	{ "fcvtps x3, d2", 0x9E680043U, "FCVTPS X of double" },
	{ "fcvtpu w3, s2", 0x1E290043U, "FCVTPU W of single" },
	{ "fcvtpu x3, s2", 0x9E290043U, "FCVTPU X of single" },
	{ "fcvtpu w3, d2", 0x1E690043U, "FCVTPU W of double" },
	{ "fcvtpu x3, d2", 0x9E690043U, "FCVTPU X of double" },
	{ "fcvtms w3, s2", 0x1E300043U, "FCVTMS W of single: rmode 10" },
	{ "fcvtms x3, s2", 0x9E300043U, "FCVTMS X of single" },
	{ "fcvtms w3, d2", 0x1E700043U, "FCVTMS W of double" },
	{ "fcvtms x3, d2", 0x9E700043U, "FCVTMS X of double" },
	{ "fcvtmu w3, s2", 0x1E310043U, "FCVTMU W of single" },
	{ "fcvtmu x3, s2", 0x9E310043U, "FCVTMU X of single" },
	{ "fcvtmu w3, d2", 0x1E710043U, "FCVTMU W of double" },
	{ "fcvtmu x3, d2", 0x9E710043U, "FCVTMU X of double" },
	{ "fcvtas w3, s2", 0x1E240043U, "FCVTAS W of single: rmode 00, opcode 100" },
	{ "fcvtas x3, s2", 0x9E240043U, "FCVTAS X of single" },
	{ "fcvtas w3, d2", 0x1E640043U, "FCVTAS W of double" },
	{ "fcvtas x0, d1", 0x9E640020U, "FCVTAS X of double" },
	{ "fcvtas x3, d2", 0x9E640043U, "FCVTAS X of double" },
	{ "fcvtau w3, s2", 0x1E250043U, "FCVTAU W of single: opcode 101" },
	{ "fcvtau x3, s2", 0x9E250043U, "FCVTAU X of single" },
	{ "fcvtau w3, d2", 0x1E650043U, "FCVTAU W of double" },
	{ "fcvtau x3, d2", 0x9E650043U, "FCVTAU X of double" },

	/* FCVT with half precision: ftype (bits 23:22) is the source, opc (bits 16:15) the destination. */
	{ "fcvt h0, s1", 0x1E23C020U, "FCVT half of single: 0x1e23c000 | 1<<5" },
	{ "fcvt h3, d2", 0x1E63C043U, "FCVT half of double: 0x1e63c000 | 2<<5 | 3" },
	{ "fcvt s3, h2", 0x1EE24043U, "FCVT single of half: 0x1ee24000 | 2<<5 | 3" },
	{ "fcvt d3, h2", 0x1EE2C043U, "FCVT double of half: 0x1ee2c000 | 2<<5 | 3" }
};

/*
 * SVC, BRK, the hints, MRS and MSR, the barriers, DC, IC, TLBI and ERET.
 */
static const struct a64_vector system_vectors[] = {
	{ "svc #0", 0xD4000001U, "SVC imm16=0: 0xD4000001" },
	{ "svc #0x1234", 0xD4024681U, "SVC imm16: 0xD4000001 | 0x1234<<5" },
	{ "svc #65535", 0xD41FFFE1U, "SVC maximum: 0xD4000001 | 65535<<5" },
	{ "brk #0", 0xD4200000U, "BRK imm16=0: 0xD4200000" },
	{ "brk #1", 0xD4200020U, "BRK imm16=1: 0xD4200000 | 1<<5" },
	{ "brk #0xf000", 0xD43E0000U, "BRK imm16: 0xD4200000 | 0xF000<<5" },
	{ "hvc #0", 0xD4000002U, "HVC imm16=0: 0xD4000002" },
	{ "hvc #65535", 0xD41FFFE2U, "HVC maximum: 0xD4000002 | 65535<<5" },
	{ "smc #0", 0xD4000003U, "SMC imm16=0: 0xD4000003" },
	{ "smc #0x1234", 0xD4024683U, "SMC imm16: 0xD4000003 | 0x1234<<5" },
	{ "nop", 0xD503201FU, "HINT #0: 0xD503201F" },
	{ "wfe", 0xD503205FU, "HINT #2: 0xD503205F" },
	{ "mrs x0, tpidr_el0", 0xD53BD040U, "MRS: o0=1 op0=3 op1=3 CRn=13 CRm=0 op2=2: 0xD5200000 | 3<<19 | 3<<16 | 13<<12 | 0<<8 | 2<<5 | 0" },
	{ "mrs x30, tpidr_el0", 0xD53BD05EU, "MRS with Rt=30: 0xD5200000 | 3<<19 | 3<<16 | 13<<12 | 0<<8 | 2<<5 | 30" },
	{ "dmb ish", 0xD5033BBFU, "DMB with CRm=0b1011: 0xD50330BF | 11<<8" },
	{ "dmb ishld", 0xD50339BFU, "DMB with CRm=0b1001: 0xD50330BF | 9<<8" },
	{ "dmb ishst", 0xD5033ABFU, "DMB with CRm=0b1010: 0xD50330BF | 10<<8" },
	{ "dmb sy", 0xD5033FBFU, "DMB with CRm=0b1111: 0xD50330BF | 15<<8" },
	{ "dmb ld", 0xD5033DBFU, "DMB with CRm=0b1101: 0xD50330BF | 13<<8" },
	{ "dmb st", 0xD5033EBFU, "DMB with CRm=0b1110: 0xD50330BF | 14<<8" },
	{ "dmb osh", 0xD50333BFU, "DMB with CRm=0b0011: 0xD50330BF | 3<<8" },
	{ "dmb nshld", 0xD50335BFU, "DMB with CRm=0b0101: 0xD50330BF | 5<<8" },
	{ "clrex", 0xD5033F5FU, "CLREX with CRm=15: 0xD503305F | 15<<8" },
	{ "mrs x0, cntvct_el0", 0xD53BE040U, "MRS CNTVCT_EL0: 0xD5200000 | 3<<19 | 3<<16 | 14<<12 | 0<<8 | 2<<5 | 0" },
	{ "mrs x1, cntfrq_el0", 0xD53BE001U, "MRS CNTFRQ_EL0: op2=0, Rt=1" },
	{ "mrs x2, cntpct_el0", 0xD53BE022U, "MRS CNTPCT_EL0: op2=1, Rt=2" },
	{ "mrs x3, tpidr_el0", 0xD53BD043U, "MRS TPIDR_EL0, Rt=3" },
	{ "mrs x4, tpidrro_el0", 0xD53BD064U, "MRS TPIDRRO_EL0: op2=3, Rt=4" },
	{ "mrs x5, ctr_el0", 0xD53B0025U, "MRS CTR_EL0: CRn=0 op2=1, Rt=5" },
	{ "mrs x6, dczid_el0", 0xD53B00E6U, "MRS DCZID_EL0: CRn=0 op2=7, Rt=6" },
	{ "mrs x7, fpcr", 0xD53B4407U, "MRS FPCR: CRn=4 CRm=4 op2=0, Rt=7" },
	{ "mrs x8, fpsr", 0xD53B4428U, "MRS FPSR: CRn=4 CRm=4 op2=1, Rt=8" },
	{ "mrs x9, nzcv", 0xD53B4209U, "MRS NZCV: CRn=4 CRm=2 op2=0, Rt=9" },
	{ "mrs x30, cntvct_el0", 0xD53BE05EU, "MRS CNTVCT_EL0 with Rt=30" },
	{ "mrs x9, cntvct_el0", 0xD53BE049U, "MRS CNTVCT_EL0 with Rt=9" },
	{ "mrs x9, cntfrq_el0", 0xD53BE009U, "MRS CNTFRQ_EL0 with Rt=9" },
	{ "mrs x9, tpidr_el0", 0xD53BD049U, "MRS TPIDR_EL0 with Rt=9" },
	{ "mrs xzr, tpidr_el0", 0xD53BD05FU, "MRS with Rt=31 (the zero register)" },
	{ "mrs x0, s3_3_c14_c0_2", 0xD53BE040U, "the general form of CNTVCT_EL0" },
	{ "mrs x0, s3_0_c0_c0_0", 0xD5380000U, "the general form with op1=0: 3<<19 | 0<<16" },
	{ "mrs x0, s2_0_c0_c0_0", 0xD5300000U, "the general form with op0=2: 2<<19" },
	{ "mrs x12, s3_7_c15_c15_7", 0xD53FFFECU, "the general form with every field at its maximum, Rt=12" },
	{ "msr tpidr_el0, x0", 0xD51BD040U, "MSR TPIDR_EL0: 0xD5000000 | 3<<19 | 3<<16 | 13<<12 | 2<<5 | 0" },
	{ "msr fpcr, x1", 0xD51B4401U, "MSR FPCR, Rt=1" },
	{ "msr fpsr, x2", 0xD51B4422U, "MSR FPSR, Rt=2" },
	{ "msr nzcv, x3", 0xD51B4203U, "MSR NZCV, Rt=3" },
	{ "msr s3_3_c13_c0_2, x30", 0xD51BD05EU, "the general form of TPIDR_EL0, Rt=30" },
	{ "msr s2_3_c4_c5_6, x7", 0xD51345C7U, "the general form with op0=2: 0xD5000000 | 2<<19 | 3<<16 | 4<<12 | 5<<8 | 6<<5 | 7" },
	{ "isb", 0xD5033FDFU, "ISB with CRm=15: 0xD50330DF | 15<<8" },
	{ "dsb ish", 0xD5033B9FU, "DSB with CRm=0b1011: 0xD503309F | 11<<8" },
	{ "dsb sy", 0xD5033F9FU, "DSB with CRm=0b1111" },
	{ "dsb ishst", 0xD5033A9FU, "DSB with CRm=0b1010" },
	{ "dsb ishld", 0xD503399FU, "DSB with CRm=0b1001" },
	{ "dsb osh", 0xD503339FU, "DSB with CRm=0b0011" },
	{ "yield", 0xD503203FU, "HINT #1: 0xD503201F | 1<<5" },
	{ "wfi", 0xD503207FU, "HINT #3: 0xD503201F | 3<<5" },
	{ "sev", 0xD503209FU, "HINT #4: 0xD503201F | 4<<5" },
	{ "sevl", 0xD50320BFU, "HINT #5: 0xD503201F | 5<<5" },
	{ "hint #0", 0xD503201FU, "HINT #0 is NOP" },
	{ "hint #1", 0xD503203FU, "HINT #1 is YIELD" },
	{ "hint #5", 0xD50320BFU, "HINT #5 is SEVL" },
	{ "hint #34", 0xD503245FU, "HINT #34: 0xD503201F | 34<<5" },
	{ "hint #127", 0xD5032FFFU, "HINT #127: 0xD503201F | 127<<5" },
	{ "bti", 0xD503241FU, "BTI is HINT #32: 0xD503201F | 32<<5" },
	{ "bti c", 0xD503245FU, "BTI c is HINT #34" },
	{ "bti j", 0xD503249FU, "BTI j is HINT #36" },
	{ "bti jc", 0xD50324DFU, "BTI jc is HINT #38" },
	{ "paciasp", 0xD503233FU, "PACIASP is HINT #25" },
	{ "autiasp", 0xD50323BFU, "AUTIASP is HINT #29" },
	{ "xpaclri", 0xD50320FFU, "XPACLRI is HINT #7" },
	{ "dgh", 0xD50320DFU, "DGH is HINT #6" },
	{ "esb", 0xD503221FU, "ESB is HINT #16" },
	{ "csdb", 0xD503229FU, "CSDB is HINT #20" },
	{ "psb csync", 0xD503223FU, "PSB CSYNC is HINT #17" },
	{ "tsb csync", 0xD503225FU, "TSB CSYNC is HINT #18" },
	{ "mrs x0, midr_el1", 0xD5380000U, "MRS MIDR_EL1: op0=3 op1=0 CRn=0 CRm=0 op2=0: 0xD5200000 | 3<<19" },
	{ "mrs x1, sctlr_el1", 0xD5381001U, "MRS SCTLR_EL1: CRn=1, Rt=1" },
	{ "msr vbar_el1, x0", 0xD518C000U, "MSR VBAR_EL1: op0=3 op1=0 CRn=12: 0xD5000000 | 3<<19 | 12<<12" },
	{ "msr tpidr_el1, x2", 0xD518D082U, "MSR TPIDR_EL1: CRn=13 op2=4, Rt=2" },
	{ "mrs x3, mdscr_el1", 0xD5300243U, "MRS MDSCR_EL1: op0=2 op1=0 CRn=0 CRm=2 op2=2, Rt=3" },
	{ "msr dbgbcr0_el1, x2", 0xD51000A2U, "MSR DBGBCR0_EL1: op0=2 op1=0 CRn=0 CRm=0 op2=5, Rt=2" },
	{ "msr dbgbvr15_el1, x1", 0xD5100F81U, "MSR DBGBVR15_EL1: CRm=15 op2=4, Rt=1" },
	{ "mrs x0, dbgwcr3_el1", 0xD53003E0U, "MRS DBGWCR3_EL1: CRm=3 op2=7" },
	{ "msr dbgwvr7_el1, x9", 0xD51007C9U, "MSR DBGWVR7_EL1: CRm=7 op2=6, Rt=9" },
	{ "msr DBGBCR10_EL1, x3", 0xD5100AA3U, "the name of a numbered debug register in upper case" },
	{ "dc civac, x0", 0xD50B7E20U, "DC CIVAC: SYS op1=3 CRn=7 CRm=14 op2=1: 0xD5080000 | 3<<16 | 7<<12 | 14<<8 | 1<<5 | 0" },
	{ "dc cvau, x1", 0xD50B7B21U, "DC CVAU: CRm=11, Rt=1" },
	{ "dc cvac, x2", 0xD50B7A22U, "DC CVAC: CRm=10, Rt=2" },
	{ "dc zva, x4", 0xD50B7424U, "DC ZVA: CRm=4, Rt=4" },
	{ "ic ivau, x5", 0xD50B7525U, "IC IVAU: CRm=5, Rt=5" },
	{ "dc cvau, x30", 0xD50B7B3EU, "DC CVAU with Rt=30" },
	{ "dc cvau, x9", 0xD50B7B29U, "DC CVAU with Rt=9" },
	{ "ic ivau, x9", 0xD50B7529U, "IC IVAU with Rt=9" },
	{ "ic iallu", 0xD508751FU, "IC IALLU: SYS op1=0 CRn=7 CRm=5 op2=0, Rt=31: 0xD5080000 | 7<<12 | 5<<8 | 31" },
	{ "ic ialluis", 0xD508711FU, "IC IALLUIS: CRm=1" },
	{ "tlbi vmalle1", 0xD508871FU, "TLBI VMALLE1: SYS op1=0 CRn=8 CRm=7 op2=0, Rt=31" },
	{ "tlbi vmalle1is", 0xD508831FU, "TLBI VMALLE1IS: CRm=3" },
	{ "tlbi vae1, x0", 0xD5088720U, "TLBI VAE1: CRm=7 op2=1, Rt=0" },
	{ "tlbi vale1is, x9", 0xD50883A9U, "TLBI VALE1IS: CRm=3 op2=5, Rt=9" },
	{ "tlbi aside1, x2", 0xD5088742U, "TLBI ASIDE1: op2=2, Rt=2" },
	{ "tlbi vaale1, x8", 0xD50887E8U, "TLBI VAALE1: op2=7, Rt=8" },
	{ "eret", 0xD69F03E0U, "ERET: the fixed word" },
	{ "mrs x1, CurrentEL", 0xD5384241U, "a system register in any case: CurrentEL op0=3 op1=0 CRn=4 CRm=2 op2=2, Rt=1" },
	{ "msr daifset, #0xf", 0xD5034FDFU, "MSR (immediate) DAIFSet: op1=3 CRn=4 CRm=15 op2=6" },
	{ "msr daifclr, #6", 0xD50346FFU, "MSR (immediate) DAIFClr: op1=3 CRm=6 op2=7" },
	{ "msr spsel, #1", 0xD50041BFU, "MSR (immediate) SPSel: op1=0 CRm=1 op2=5" },
	{ "msr pan, #1", 0xD500419FU, "MSR (immediate) PAN: op1=0 op2=4" },
	{ "msr uao, #1", 0xD500417FU, "MSR (immediate) UAO: op1=0 op2=3" },
	{ "msr dit, #1", 0xD503415FU, "MSR (immediate) DIT: op1=3 op2=2" },
	{ "msr ssbs, #1", 0xD503413FU, "MSR (immediate) SSBS: op1=3 op2=1" },
	{ "msr DAIFSet, #2", 0xD50342DFU, "a processor state field in any case" },
	{ "msr spsel, x0", 0xD5184200U, "MSR (register) SPSel: the register form stays" },
	{ "mrs x0, TPIDR_EL0", 0xD53BD040U, "TPIDR_EL0 written in upper case is the same register" },
	{ "add w9, w9, 40", 0x1100A129U, "ADD of an immediate written without the hash: the same word as #40" },
	{ "mov x9, 40", 0xD2800509U, "MOVZ x9, #40 written without the hash" },

	/* The condition NV, the barriers written with a number, the speculation barriers and the exception and debug instructions. */
	{ "csel x0, x1, x2, nv", 0x9A82F020U, "CSEL with NV: 0x9A800000 | 2<<16 | 15<<12 | 1<<5" },
	{ "dmb #0", 0xD50330BFU, "DMB with CRm=0" },
	{ "dmb #11", 0xD5033BBFU, "DMB with CRm=11: 0xD50330BF | 11<<8" },
	{ "dsb #11", 0xD5033B9FU, "DSB with CRm=11: 0xD503309F | 11<<8" },
	{ "isb sy", 0xD5033FDFU, "ISB SY is ISB" },
	{ "isb #3", 0xD50333DFU, "ISB with CRm=3: 0xD50330DF | 3<<8" },
	{ "clrex #3", 0xD503335FU, "CLREX with CRm=3: 0xD503305F | 3<<8" },
	{ "clrex #15", 0xD5033F5FU, "CLREX #15 is CLREX" },
	{ "ssbb", 0xD503309FU, "SSBB: DSB with CRm=0" },
	{ "pssbb", 0xD503349FU, "PSSBB: DSB with CRm=4" },
	{ "hlt #0x1234", 0xD4424680U, "HLT: 0xD4400000 | 0x1234<<5" },
	{ "dcps1", 0xD4A00001U, "DCPS1 without an immediate" },
	{ "dcps2 #1", 0xD4A00022U, "DCPS2: 0xD4A00002 | 1<<5" },
	{ "dcps3 #65535", 0xD4BFFFE3U, "DCPS3: 0xD4A00003 | 0xFFFF<<5" },
	{ "dcps1 #0", 0xD4A00001U, "DCPS1 with 0" },
	{ "dcps2", 0xD4A00002U, "DCPS2 without an immediate" },
	{ "dcps3", 0xD4A00003U, "DCPS3 without an immediate" },
	{ "drps", 0xD6BF03E0U, "DRPS" },
	{ "udf #0", 0x00000000U, "UDF: the word 0" },
	{ "udf #65535", 0x0000FFFFU, "UDF: the immediate in bits 15:0" },

	/* The operations of at, dc and tlbi: op1 bits 18:16, CRn 15:12, CRm 11:8, op2 7:5 of SYS (0xD5080000), Rt 4:0 (31 without a register). */
	{ "at s1e1r, x0", 0xD5087800U, "AT S1E1R: CRn=7 CRm=8 op2=0" },
	{ "at s1e1w, x1", 0xD5087821U, "AT S1E1W: op2=1" },
	{ "at s1e0r, x5", 0xD5087845U, "AT S1E0R: op2=2" },
	{ "at s1e0w, xzr", 0xD508787FU, "AT S1E0W: op2=3" },
	{ "at s1e2r, x2", 0xD50C7802U, "AT S1E2R: op1=4 op2=0" },
	{ "at s1e2w, x6", 0xD50C7826U, "AT S1E2W: op1=4 op2=1" },
	{ "at s12e1r, x7", 0xD50C7887U, "AT S12E1R: op1=4 op2=4" },
	{ "at s12e1w, x8", 0xD50C78A8U, "AT S12E1W: op1=4 op2=5" },
	{ "at s12e0r, x9", 0xD50C78C9U, "AT S12E0R: op1=4 op2=6" },
	{ "at s12e0w, x3", 0xD50C78E3U, "AT S12E0W: op1=4 op2=7" },
	{ "at s1e3r, x10", 0xD50E780AU, "AT S1E3R: op1=6 op2=0" },
	{ "at s1e3w, x4", 0xD50E7824U, "AT S1E3W: op1=6 op2=1" },
	{ "dc ivac, x1", 0xD5087621U, "DC IVAC: CRn=7 CRm=6 op2=1" },
	{ "dc isw, x2", 0xD5087642U, "DC ISW: CRm=6 op2=2" },
	{ "dc csw, x3", 0xD5087A43U, "DC CSW: CRm=10 op2=2" },
	{ "dc cisw, x4", 0xD5087E44U, "DC CISW: CRm=14 op2=2" },
	{ "tlbi ipas2e1is, x0", 0xD50C8020U, "TLBI IPAS2E1IS: op1=4 CRm=0 op2=1" },
	{ "tlbi ipas2le1is, x1", 0xD50C80A1U, "TLBI IPAS2LE1IS: op2=5" },
	{ "tlbi alle2is", 0xD50C831FU, "TLBI ALLE2IS: op1=4 CRm=3 op2=0" },
	{ "tlbi vae2is, x2", 0xD50C8322U, "TLBI VAE2IS" },
	{ "tlbi alle1is", 0xD50C839FU, "TLBI ALLE1IS: op2=4" },
	{ "tlbi vale2is, x3", 0xD50C83A3U, "TLBI VALE2IS" },
	{ "tlbi vmalls12e1is", 0xD50C83DFU, "TLBI VMALLS12E1IS: op2=6" },
	{ "tlbi ipas2e1, x4", 0xD50C8424U, "TLBI IPAS2E1: CRm=4" },
	{ "tlbi ipas2le1, x5", 0xD50C84A5U, "TLBI IPAS2LE1" },
	{ "tlbi alle2", 0xD50C871FU, "TLBI ALLE2: CRm=7" },
	{ "tlbi vae2, x6", 0xD50C8726U, "TLBI VAE2" },
	{ "tlbi alle1", 0xD50C879FU, "TLBI ALLE1" },
	{ "tlbi vale2, x7", 0xD50C87A7U, "TLBI VALE2" },
	{ "tlbi vmalls12e1", 0xD50C87DFU, "TLBI VMALLS12E1" },
	{ "tlbi alle3is", 0xD50E831FU, "TLBI ALLE3IS: op1=6" },
	{ "tlbi vae3is, x8", 0xD50E8328U, "TLBI VAE3IS" },
	{ "tlbi vale3is, x9", 0xD50E83A9U, "TLBI VALE3IS" },
	{ "tlbi alle3", 0xD50E871FU, "TLBI ALLE3" },
	{ "tlbi vae3, x10", 0xD50E872AU, "TLBI VAE3" },
	{ "tlbi vale3, x11", 0xD50E87ABU, "TLBI VALE3" }
};

/*
 * Load-acquire, store-release and the exclusive pairs.
 */
static const struct a64_vector atomic_vectors[] = {
	{ "ldar x3, [x4]", 0xC8DFFC83U, "LDAR 64-bit: size=11, fixed Rs and Rt2 = 31: 0xc8dffc00 | 4<<5 | 3" },
	{ "ldar w3, [x4]", 0x88DFFC83U, "LDAR 32-bit: size=10: 0x88dffc00 | 4<<5 | 3" },
	{ "ldar x3, [sp]", 0xC8DFFFE3U, "LDAR with base sp: 0xc8dffc00 | 31<<5 | 3" },
	{ "stlr x3, [x4]", 0xC89FFC83U, "STLR 64-bit: size=11, fixed Rs and Rt2 = 31: 0xc89ffc00 | 4<<5 | 3" },
	{ "stlr w3, [x4]", 0x889FFC83U, "STLR 32-bit: size=10: 0x889ffc00 | 4<<5 | 3" },
	{ "stlr x3, [sp]", 0xC89FFFE3U, "STLR with base sp: 0xc89ffc00 | 31<<5 | 3" },
	{ "ldaxr x3, [x4]", 0xC85FFC83U, "LDAXR 64-bit: size=11, fixed Rs and Rt2 = 31: 0xc85ffc00 | 4<<5 | 3" },
	{ "ldaxr w3, [x4]", 0x885FFC83U, "LDAXR 32-bit: size=10: 0x885ffc00 | 4<<5 | 3" },
	{ "ldaxr x3, [sp]", 0xC85FFFE3U, "LDAXR with base sp: 0xc85ffc00 | 31<<5 | 3" },
	{ "ldarb w3, [x4]", 0x08DFFC83U, "LDARB: size=00 (byte) or 01 (halfword): 0x8dffc00 | 4<<5 | 3" },
	{ "ldarh w3, [x4]", 0x48DFFC83U, "LDARH: size=00 (byte) or 01 (halfword): 0x48dffc00 | 4<<5 | 3" },
	{ "stlrb w3, [x4]", 0x089FFC83U, "STLRB: size=00 (byte) or 01 (halfword): 0x89ffc00 | 4<<5 | 3" },
	{ "stlrh w3, [x4]", 0x489FFC83U, "STLRH: size=00 (byte) or 01 (halfword): 0x489ffc00 | 4<<5 | 3" },
	{ "ldaxrb w3, [x4]", 0x085FFC83U, "LDAXRB: size=00 (byte) or 01 (halfword): 0x85ffc00 | 4<<5 | 3" },
	{ "ldaxrh w3, [x4]", 0x485FFC83U, "LDAXRH: size=00 (byte) or 01 (halfword): 0x485ffc00 | 4<<5 | 3" },
	{ "stlxr w2, x3, [x4]", 0xC802FC83U, "STLXR 64-bit: Rs=2: 0xC800FC00 | 2<<16 | 4<<5 | 3" },
	{ "stlxr w2, w3, [x4]", 0x8802FC83U, "STLXR 32-bit: 0x8800FC00 | 2<<16 | 4<<5 | 3" },
	{ "stlxrb w2, w3, [x4]", 0x0802FC83U, "STLXRB: 0x0800FC00 | 2<<16 | 4<<5 | 3" },
	{ "stlxrh w2, w3, [x4]", 0x4802FC83U, "STLXRH: 0x4800FC00 | 2<<16 | 4<<5 | 3" },
	{ "stlxr w15, x13, [x9]", 0xC80FFD2DU, "STLXR as used by the exclusive loop: 0xC800FC00 | 15<<16 | 9<<5 | 13" },
	{ "ldaxr x12, [x9]", 0xC85FFD2CU, "LDAXR as used by the exclusive loop: 0xC85FFC00 | 9<<5 | 12" },
	{ "cbnz w15, 1b", 0x3500000FU, "CBNZ 32-bit: the label 1b is this instruction, offset 0: 0x35000000 | 0<<5 | 15" },
	{ "ldxr x3, [x4]", 0xC85F7C83U, "LDXR 64-bit: size=11, o0=0, Rs and Rt2 = 31: 0xC85F7C00 | 4<<5 | 3" },
	{ "ldxr w3, [sp]", 0x885F7FE3U, "LDXR 32-bit with base sp: 0x885F7C00 | 31<<5 | 3" },
	{ "ldxrb w3, [x4]", 0x085F7C83U, "LDXRB: size=00: 0x85F7C00 | 4<<5 | 3" },
	{ "ldxrh w3, [x4]", 0x485F7C83U, "LDXRH: size=01: 0x485F7C00 | 4<<5 | 3" },
	{ "stxr w2, x3, [x4]", 0xC8027C83U, "STXR 64-bit: Rs=2, Rt2 = 31: 0xC8007C00 | 2<<16 | 4<<5 | 3" },
	{ "stxr w2, w3, [x4]", 0x88027C83U, "STXR 32-bit: 0x88007C00 | 2<<16 | 4<<5 | 3" },
	{ "stxrb w2, w3, [x4]", 0x08027C83U, "STXRB: 0x8007C00 | 2<<16 | 4<<5 | 3" },
	{ "stxrh w2, w3, [sp]", 0x48027FE3U, "STXRH with base sp: 0x48007C00 | 2<<16 | 31<<5 | 3" },
	{ "ldxp x1, x2, [x3]", 0xC87F0861U, "LDXP 64-bit: o1=1 (pair), Rs = 31, Rt2 in 14:10: 0xC87F0000 | 2<<10 | 3<<5 | 1" },
	{ "ldxp w1, w2, [x3]", 0x887F0861U, "LDXP 32-bit: 0x887F0000 | 2<<10 | 3<<5 | 1" },
	{ "ldaxp x1, x2, [x3]", 0xC87F8861U, "LDAXP 64-bit: o0=1: 0xC87F8000 | 2<<10 | 3<<5 | 1" },
	{ "ldaxp w1, w2, [sp]", 0x887F8BE1U, "LDAXP 32-bit with base sp: 0x887F8000 | 2<<10 | 31<<5 | 1" },
	{ "stxp w4, x1, x2, [x3]", 0xC8240861U, "STXP 64-bit: Rs=4, Rt2=2: 0xC8200000 | 4<<16 | 2<<10 | 3<<5 | 1" },
	{ "stxp w4, w1, w2, [x3]", 0x88240861U, "STXP 32-bit: 0x88200000 | 4<<16 | 2<<10 | 3<<5 | 1" },
	{ "stlxp w4, x1, x2, [x3]", 0xC8248861U, "STLXP 64-bit: o0=1: 0xC8208000 | 4<<16 | 2<<10 | 3<<5 | 1" },
	{ "stlxp w0, w1, w2, [sp]", 0x88208BE1U, "STLXP 32-bit with base sp: 0x88208000 | 0<<16 | 2<<10 | 31<<5 | 1" },

	/* The atomic memory operations and swap of Armv8.1: size in bits 31:30, A bit 23, R bit 22, Rs 20:16, Rn 9:5, Rt 4:0. */
	{ "ldaddb w1, w2, [x3]", 0x38210062U, "LDADDB: 0x38200000 | 1<<16 | 3<<5 | 2" },
	{ "ldaddah w1, w2, [x3]", 0x78A10062U, "LDADDAH: size=01, A: 0x38200000 | 1<<30 | 1<<23 | 1<<16 | 3<<5 | 2" },
	{ "ldaddl w1, w2, [x3]", 0xB8610062U, "LDADDL 32-bit: size=10, R: 0x38200000 | 2<<30 | 1<<22 | 1<<16 | 3<<5 | 2" },
	{ "ldaddal x1, x2, [x3]", 0xF8E10062U, "LDADDAL 64-bit: size=11, A and R" },
	{ "ldadd x0, x1, [x2, #0]", 0xF8200041U, "LDADD with an offset of 0: 0xF8200000 | 0<<16 | 2<<5 | 1" },
	{ "ldclrb w1, w2, [x3]", 0x38211062U, "LDCLRB: opc 001 in bits 14:12" },
	{ "ldclrah w1, w2, [x3]", 0x78A11062U, "LDCLRAH" },
	{ "ldclrl w1, w2, [x3]", 0xB8611062U, "LDCLRL 32-bit" },
	{ "ldclral x1, x2, [x3]", 0xF8E11062U, "LDCLRAL 64-bit" },
	{ "ldeorb w1, w2, [x3]", 0x38212062U, "LDEORB: opc 010" },
	{ "ldeorah w1, w2, [x3]", 0x78A12062U, "LDEORAH" },
	{ "ldeorl w1, w2, [x3]", 0xB8612062U, "LDEORL 32-bit" },
	{ "ldeoral x1, x2, [x3]", 0xF8E12062U, "LDEORAL 64-bit" },
	{ "ldsetb w1, w2, [x3]", 0x38213062U, "LDSETB: opc 011" },
	{ "ldsetah w1, w2, [x3]", 0x78A13062U, "LDSETAH" },
	{ "ldsetl w1, w2, [x3]", 0xB8613062U, "LDSETL 32-bit" },
	{ "ldsetal x1, x2, [x3]", 0xF8E13062U, "LDSETAL 64-bit" },
	{ "ldsmaxb w1, w2, [x3]", 0x38214062U, "LDSMAXB: opc 100" },
	{ "ldsmaxah w1, w2, [x3]", 0x78A14062U, "LDSMAXAH" },
	{ "ldsmaxl w1, w2, [x3]", 0xB8614062U, "LDSMAXL 32-bit" },
	{ "ldsmaxal x1, x2, [x3]", 0xF8E14062U, "LDSMAXAL 64-bit" },
	{ "ldsmaxalb w0, w1, [x2]", 0x38E04041U, "LDSMAXALB: 0x38204000 | A | R | 2<<5 | 1" },
	{ "ldsminb w1, w2, [x3]", 0x38215062U, "LDSMINB: opc 101" },
	{ "ldsminah w1, w2, [x3]", 0x78A15062U, "LDSMINAH" },
	{ "ldsminl w1, w2, [x3]", 0xB8615062U, "LDSMINL 32-bit" },
	{ "ldsminal x1, x2, [x3]", 0xF8E15062U, "LDSMINAL 64-bit" },
	{ "ldumaxb w1, w2, [x3]", 0x38216062U, "LDUMAXB: opc 110" },
	{ "ldumaxah w1, w2, [x3]", 0x78A16062U, "LDUMAXAH" },
	{ "ldumaxl w1, w2, [x3]", 0xB8616062U, "LDUMAXL 32-bit" },
	{ "ldumaxal x1, x2, [x3]", 0xF8E16062U, "LDUMAXAL 64-bit" },
	{ "lduminb w1, w2, [x3]", 0x38217062U, "LDUMINB: opc 111" },
	{ "lduminah w1, w2, [x3]", 0x78A17062U, "LDUMINAH" },
	{ "lduminl w1, w2, [x3]", 0xB8617062U, "LDUMINL 32-bit" },
	{ "lduminal x1, x2, [x3]", 0xF8E17062U, "LDUMINAL 64-bit" },
	{ "ldumin x0, xzr, [sp]", 0xF82073FFU, "LDUMIN with Rt xzr and base sp: 0xF8207000 | 31<<5 | 31" },
	{ "swpb w1, w2, [x3]", 0x38218062U, "SWPB: o3=1, opc 000" },
	{ "swpah w1, w2, [x3]", 0x78A18062U, "SWPAH" },
	{ "swpl w1, w2, [x3]", 0xB8618062U, "SWPL 32-bit" },
	{ "swpal x0, x0, [x1]", 0xF8E08020U, "SWPAL 64-bit: 0xF8E08000 | 1<<5" },

	/* Compare and swap: L (acquire) bit 22, o0 (release) bit 15. */
	{ "casb w1, w2, [x3]", 0x08A17C62U, "CASB: 0x08A07C00 | 1<<16 | 3<<5 | 2" },
	{ "casah w1, w2, [x3]", 0x48E17C62U, "CASAH: size=01, L: 0x48A07C00 | 1<<22" },
	{ "casl w1, w2, [x3]", 0x88A1FC62U, "CASL 32-bit: size=10, o0: 0x88A07C00 | 1<<15" },
	{ "casal x1, x2, [x3]", 0xC8E1FC62U, "CASAL 64-bit: size=11, L and o0" },
	{ "cas w0, w1, [x2]", 0x88A07C41U, "CAS 32-bit: 0x88A07C00 | 2<<5 | 1" },
	{ "casp w0, w1, w2, w3, [x4]", 0x08207C82U, "CASP 32-bit pair: 0x08207C00 | 4<<5 | 2" },
	{ "casp x0, x1, x2, x3, [x4]", 0x48207C82U, "CASP 64-bit pair: bit 30" },
	{ "caspa x0, x1, x2, x3, [x4]", 0x48607C82U, "CASPA: bit 22" },
	{ "caspl w2, w3, w4, w5, [sp]", 0x0822FFE4U, "CASPL with base sp: 0x08207C00 | 2<<16 | 1<<15 | 31<<5 | 4" },
	{ "caspal x30, xzr, x4, x5, [x6]", 0x487EFCC4U, "CASPAL with the pair x30, xzr: 0x483E7CC4 | 1<<22 | 1<<15" },
	{ "casp x30, xzr, x4, x5, [x6]", 0x483E7CC4U, "CASP with the pair x30, xzr: 0x48207C00 | 30<<16 | 6<<5 | 4" },

	/* The st<op> forms: the memory operation with the zero register as Rt, and no acquire. */
	{ "stadd w1, [x3]", 0xB821007FU, "STADD 32-bit: 0xB8200000 | 1<<16 | 3<<5 | 31" },
	{ "staddlb w0, [x1]", 0x3860003FU, "STADDLB: 0x38600000 | 1<<5 | 31" },
	{ "stclrb w1, [x3]", 0x3821107FU, "STCLRB" },
	{ "steorlh w1, [x3]", 0x7861207FU, "STEORLH: size=01, R" },
	{ "stsetl x1, [x3]", 0xF861307FU, "STSETL 64-bit" },
	{ "stsmax x1, [x3]", 0xF821407FU, "STSMAX 64-bit" },
	{ "stsminlb w1, [x3]", 0x3861507FU, "STSMINLB" },
	{ "stumaxh w1, [x3]", 0x7821607FU, "STUMAXH" },
	{ "stuminl w1, [x3]", 0xB861707FU, "STUMINL 32-bit" },

	/* A written offset of 0 is taken by these forms, though not by the loads and stores of structures; the word is the same. */
	{ "ldar x3, [x4, #0]", 0xC8DFFC83U, "LDAR 64-bit with #0: 0xc8dffc00 | 4<<5 | 3" },
	{ "ldxr x3, [x4, #0]", 0xC85F7C83U, "LDXR 64-bit with #0: 0xc85f7c00 | 4<<5 | 3" },
	{ "stxr w2, x3, [x4, #0]", 0xC8027C83U, "STXR 64-bit with #0: 0xC8007C00 | 2<<16 | 4<<5 | 3" },
	{ "ldaxp x1, x2, [x3, #0]", 0xC87F8861U, "LDAXP 64-bit with #0: 0xC87F8000 | 2<<10 | 3<<5 | 1" },
	{ "ldadd w1, w2, [x3, #0]", 0xB8210062U, "LDADD 32-bit with #0: 0xB8200000 | 1<<16 | 3<<5 | 2" },
	{ "swp x1, x2, [sp, #0]", 0xF82183E2U, "SWP 64-bit with #0: 0xF8208000 | 1<<16 | 31<<5 | 2" },
	{ "stadd w1, [x3, #0]", 0xB821007FU, "STADD 32-bit with #0: 0xB8200000 | 1<<16 | 3<<5 | 31" },
	{ "casp x0, x1, x2, x3, [x4, #0]", 0x48207C82U, "CASP 64-bit pair with #0: 0x48207C00 | 4<<5 | 2" }
};

/*
 * The integer vector instructions: three registers of the same shape, the logical ones, one register and one destination, and
 * across the lanes.  Each word is the base of its form with the fields: Rd in bits 4:0, Rn in 9:5, Rm in 20:16, the element size in
 * 23:22, Q in bit 30, and the scalar class in bits 30 and 28.
 */
static const struct a64_vector vec_int_vectors[] = {
	{ "shadd v7.8b, v18.8b, v5.8b", 0x0E250647U, "SHADD: 0x0E200400 | 7 | 18<<5 | 5<<16" },
	{ "shadd v8.4s, v19.4s, v6.4s", 0x4EA60668U, "SHADD: 0x0E200400 | 8 | 19<<5 | 6<<16 | Q<<30 | 2<<22 (size)" },
	{ "uhadd v9.8b, v20.8b, v7.8b", 0x2E270689U, "UHADD: 0x2E200400 | 9 | 20<<5 | 7<<16" },
	{ "uhadd v10.4s, v21.4s, v8.4s", 0x6EA806AAU, "UHADD: 0x2E200400 | 10 | 21<<5 | 8<<16 | Q<<30 | 2<<22 (size)" },
	{ "sqadd v11.8b, v22.8b, v9.8b", 0x0E290ECBU, "SQADD: 0x0E200C00 | 11 | 22<<5 | 9<<16" },
	{ "sqadd v12.2d, v23.2d, v10.2d", 0x4EEA0EECU, "SQADD: 0x0E200C00 | 12 | 23<<5 | 10<<16 | Q<<30 | 3<<22 (size)" },
	{ "sqadd d13, d24, d11", 0x5EEB0F0DU, "SQADD: 0x0E200C00 | 0x50000000 (scalar) | 13 | 24<<5 | 11<<16 | 3<<22 (size)" },
	{ "uqadd v14.8b, v25.8b, v12.8b", 0x2E2C0F2EU, "UQADD: 0x2E200C00 | 14 | 25<<5 | 12<<16" },
	{ "uqadd v15.2d, v26.2d, v13.2d", 0x6EED0F4FU, "UQADD: 0x2E200C00 | 15 | 26<<5 | 13<<16 | Q<<30 | 3<<22 (size)" },
	{ "uqadd d16, d27, d14", 0x7EEE0F70U, "UQADD: 0x2E200C00 | 0x50000000 (scalar) | 16 | 27<<5 | 14<<16 | 3<<22 (size)" },
	{ "srhadd v17.8b, v28.8b, v15.8b", 0x0E2F1791U, "SRHADD: 0x0E201400 | 17 | 28<<5 | 15<<16" },
	{ "srhadd v18.4s, v29.4s, v0.4s", 0x4EA017B2U, "SRHADD: 0x0E201400 | 18 | 29<<5 | 0<<16 | Q<<30 | 2<<22 (size)" },
	{ "urhadd v19.8b, v30.8b, v1.8b", 0x2E2117D3U, "URHADD: 0x2E201400 | 19 | 30<<5 | 1<<16" },
	{ "urhadd v20.4s, v31.4s, v2.4s", 0x6EA217F4U, "URHADD: 0x2E201400 | 20 | 31<<5 | 2<<16 | Q<<30 | 2<<22 (size)" },
	{ "shsub v21.8b, v0.8b, v3.8b", 0x0E232415U, "SHSUB: 0x0E202400 | 21 | 0<<5 | 3<<16" },
	{ "shsub v22.4s, v1.4s, v4.4s", 0x4EA42436U, "SHSUB: 0x0E202400 | 22 | 1<<5 | 4<<16 | Q<<30 | 2<<22 (size)" },
	{ "uhsub v23.8b, v2.8b, v5.8b", 0x2E252457U, "UHSUB: 0x2E202400 | 23 | 2<<5 | 5<<16" },
	{ "uhsub v24.4s, v3.4s, v6.4s", 0x6EA62478U, "UHSUB: 0x2E202400 | 24 | 3<<5 | 6<<16 | Q<<30 | 2<<22 (size)" },
	{ "sqsub v25.8b, v4.8b, v7.8b", 0x0E272C99U, "SQSUB: 0x0E202C00 | 25 | 4<<5 | 7<<16" },
	{ "sqsub v26.2d, v5.2d, v8.2d", 0x4EE82CBAU, "SQSUB: 0x0E202C00 | 26 | 5<<5 | 8<<16 | Q<<30 | 3<<22 (size)" },
	{ "sqsub d27, d6, d9", 0x5EE92CDBU, "SQSUB: 0x0E202C00 | 0x50000000 (scalar) | 27 | 6<<5 | 9<<16 | 3<<22 (size)" },
	{ "uqsub v28.8b, v7.8b, v10.8b", 0x2E2A2CFCU, "UQSUB: 0x2E202C00 | 28 | 7<<5 | 10<<16" },
	{ "uqsub v29.2d, v8.2d, v11.2d", 0x6EEB2D1DU, "UQSUB: 0x2E202C00 | 29 | 8<<5 | 11<<16 | Q<<30 | 3<<22 (size)" },
	{ "uqsub d30, d9, d12", 0x7EEC2D3EU, "UQSUB: 0x2E202C00 | 0x50000000 (scalar) | 30 | 9<<5 | 12<<16 | 3<<22 (size)" },
	{ "cmgt v31.8b, v10.8b, v13.8b", 0x0E2D355FU, "CMGT: 0x0E203400 | 31 | 10<<5 | 13<<16" },
	{ "cmgt v0.2d, v11.2d, v14.2d", 0x4EEE3560U, "CMGT: 0x0E203400 | 0 | 11<<5 | 14<<16 | Q<<30 | 3<<22 (size)" },
	{ "cmgt d1, d12, d15", 0x5EEF3581U, "CMGT: 0x0E203400 | 0x50000000 (scalar) | 1 | 12<<5 | 15<<16 | 3<<22 (size)" },
	{ "cmhi v2.8b, v13.8b, v0.8b", 0x2E2035A2U, "CMHI: 0x2E203400 | 2 | 13<<5 | 0<<16" },
	{ "cmhi v3.2d, v14.2d, v1.2d", 0x6EE135C3U, "CMHI: 0x2E203400 | 3 | 14<<5 | 1<<16 | Q<<30 | 3<<22 (size)" },
	{ "cmhi d4, d15, d2", 0x7EE235E4U, "CMHI: 0x2E203400 | 0x50000000 (scalar) | 4 | 15<<5 | 2<<16 | 3<<22 (size)" },
	{ "cmge v5.8b, v16.8b, v3.8b", 0x0E233E05U, "CMGE: 0x0E203C00 | 5 | 16<<5 | 3<<16" },
	{ "cmge v6.2d, v17.2d, v4.2d", 0x4EE43E26U, "CMGE: 0x0E203C00 | 6 | 17<<5 | 4<<16 | Q<<30 | 3<<22 (size)" },
	{ "cmge d7, d18, d5", 0x5EE53E47U, "CMGE: 0x0E203C00 | 0x50000000 (scalar) | 7 | 18<<5 | 5<<16 | 3<<22 (size)" },
	{ "cmhs v8.8b, v19.8b, v6.8b", 0x2E263E68U, "CMHS: 0x2E203C00 | 8 | 19<<5 | 6<<16" },
	{ "cmhs v9.2d, v20.2d, v7.2d", 0x6EE73E89U, "CMHS: 0x2E203C00 | 9 | 20<<5 | 7<<16 | Q<<30 | 3<<22 (size)" },
	{ "cmhs d10, d21, d8", 0x7EE83EAAU, "CMHS: 0x2E203C00 | 0x50000000 (scalar) | 10 | 21<<5 | 8<<16 | 3<<22 (size)" },
	{ "cmtst v11.8b, v22.8b, v9.8b", 0x0E298ECBU, "CMTST: 0x0E208C00 | 11 | 22<<5 | 9<<16" },
	{ "cmtst v12.2d, v23.2d, v10.2d", 0x4EEA8EECU, "CMTST: 0x0E208C00 | 12 | 23<<5 | 10<<16 | Q<<30 | 3<<22 (size)" },
	{ "cmtst d13, d24, d11", 0x5EEB8F0DU, "CMTST: 0x0E208C00 | 0x50000000 (scalar) | 13 | 24<<5 | 11<<16 | 3<<22 (size)" },
	{ "cmeq v14.8b, v25.8b, v12.8b", 0x2E2C8F2EU, "CMEQ: 0x2E208C00 | 14 | 25<<5 | 12<<16" },
	{ "cmeq v15.2d, v26.2d, v13.2d", 0x6EED8F4FU, "CMEQ: 0x2E208C00 | 15 | 26<<5 | 13<<16 | Q<<30 | 3<<22 (size)" },
	{ "cmeq d16, d27, d14", 0x7EEE8F70U, "CMEQ: 0x2E208C00 | 0x50000000 (scalar) | 16 | 27<<5 | 14<<16 | 3<<22 (size)" },
	{ "cmlt v17.8b, v28.8b, v15.8b", 0x0E3C35F1U, "CMLT: 0x0E203400 | 17 | 28<<16 | 15<<5" },
	{ "cmlt v18.2d, v29.2d, v0.2d", 0x4EFD3412U, "CMLT: 0x0E203400 | 18 | 29<<16 | 0<<5 | Q<<30 | 3<<22 (size)" },
	{ "cmlt d19, d30, d1", 0x5EFE3433U, "CMLT: 0x0E203400 | 0x50000000 (scalar) | 19 | 30<<16 | 1<<5 | 3<<22 (size)" },
	{ "cmlo v20.8b, v31.8b, v2.8b", 0x2E3F3454U, "CMLO: 0x2E203400 | 20 | 31<<16 | 2<<5" },
	{ "cmlo v21.2d, v0.2d, v3.2d", 0x6EE03475U, "CMLO: 0x2E203400 | 21 | 0<<16 | 3<<5 | Q<<30 | 3<<22 (size)" },
	{ "cmlo d22, d1, d4", 0x7EE13496U, "CMLO: 0x2E203400 | 0x50000000 (scalar) | 22 | 1<<16 | 4<<5 | 3<<22 (size)" },
	{ "cmle v23.8b, v2.8b, v5.8b", 0x0E223CB7U, "CMLE: 0x0E203C00 | 23 | 2<<16 | 5<<5" },
	{ "cmle v24.2d, v3.2d, v6.2d", 0x4EE33CD8U, "CMLE: 0x0E203C00 | 24 | 3<<16 | 6<<5 | Q<<30 | 3<<22 (size)" },
	{ "cmle d25, d4, d7", 0x5EE43CF9U, "CMLE: 0x0E203C00 | 0x50000000 (scalar) | 25 | 4<<16 | 7<<5 | 3<<22 (size)" },
	{ "cmls v26.8b, v5.8b, v8.8b", 0x2E253D1AU, "CMLS: 0x2E203C00 | 26 | 5<<16 | 8<<5" },
	{ "cmls v27.2d, v6.2d, v9.2d", 0x6EE63D3BU, "CMLS: 0x2E203C00 | 27 | 6<<16 | 9<<5 | Q<<30 | 3<<22 (size)" },
	{ "cmls d28, d7, d10", 0x7EE73D5CU, "CMLS: 0x2E203C00 | 0x50000000 (scalar) | 28 | 7<<16 | 10<<5 | 3<<22 (size)" },
	{ "sshl v29.8b, v8.8b, v11.8b", 0x0E2B451DU, "SSHL: 0x0E204400 | 29 | 8<<5 | 11<<16" },
	{ "sshl v30.2d, v9.2d, v12.2d", 0x4EEC453EU, "SSHL: 0x0E204400 | 30 | 9<<5 | 12<<16 | Q<<30 | 3<<22 (size)" },
	{ "sshl d31, d10, d13", 0x5EED455FU, "SSHL: 0x0E204400 | 0x50000000 (scalar) | 31 | 10<<5 | 13<<16 | 3<<22 (size)" },
	{ "ushl v0.8b, v11.8b, v14.8b", 0x2E2E4560U, "USHL: 0x2E204400 | 0 | 11<<5 | 14<<16" },
	{ "ushl v1.2d, v12.2d, v15.2d", 0x6EEF4581U, "USHL: 0x2E204400 | 1 | 12<<5 | 15<<16 | Q<<30 | 3<<22 (size)" },
	{ "ushl d2, d13, d0", 0x7EE045A2U, "USHL: 0x2E204400 | 0x50000000 (scalar) | 2 | 13<<5 | 0<<16 | 3<<22 (size)" },
	{ "sqshl v3.8b, v14.8b, v1.8b", 0x0E214DC3U, "SQSHL: 0x0E204C00 | 3 | 14<<5 | 1<<16" },
	{ "sqshl v4.2d, v15.2d, v2.2d", 0x4EE24DE4U, "SQSHL: 0x0E204C00 | 4 | 15<<5 | 2<<16 | Q<<30 | 3<<22 (size)" },
	{ "sqshl d5, d16, d3", 0x5EE34E05U, "SQSHL: 0x0E204C00 | 0x50000000 (scalar) | 5 | 16<<5 | 3<<16 | 3<<22 (size)" },
	{ "uqshl v6.8b, v17.8b, v4.8b", 0x2E244E26U, "UQSHL: 0x2E204C00 | 6 | 17<<5 | 4<<16" },
	{ "uqshl v7.2d, v18.2d, v5.2d", 0x6EE54E47U, "UQSHL: 0x2E204C00 | 7 | 18<<5 | 5<<16 | Q<<30 | 3<<22 (size)" },
	{ "uqshl d8, d19, d6", 0x7EE64E68U, "UQSHL: 0x2E204C00 | 0x50000000 (scalar) | 8 | 19<<5 | 6<<16 | 3<<22 (size)" },
	{ "srshl v9.8b, v20.8b, v7.8b", 0x0E275689U, "SRSHL: 0x0E205400 | 9 | 20<<5 | 7<<16" },
	{ "srshl v10.2d, v21.2d, v8.2d", 0x4EE856AAU, "SRSHL: 0x0E205400 | 10 | 21<<5 | 8<<16 | Q<<30 | 3<<22 (size)" },
	{ "srshl d11, d22, d9", 0x5EE956CBU, "SRSHL: 0x0E205400 | 0x50000000 (scalar) | 11 | 22<<5 | 9<<16 | 3<<22 (size)" },
	{ "urshl v12.8b, v23.8b, v10.8b", 0x2E2A56ECU, "URSHL: 0x2E205400 | 12 | 23<<5 | 10<<16" },
	{ "urshl v13.2d, v24.2d, v11.2d", 0x6EEB570DU, "URSHL: 0x2E205400 | 13 | 24<<5 | 11<<16 | Q<<30 | 3<<22 (size)" },
	{ "urshl d14, d25, d12", 0x7EEC572EU, "URSHL: 0x2E205400 | 0x50000000 (scalar) | 14 | 25<<5 | 12<<16 | 3<<22 (size)" },
	{ "sqrshl v15.8b, v26.8b, v13.8b", 0x0E2D5F4FU, "SQRSHL: 0x0E205C00 | 15 | 26<<5 | 13<<16" },
	{ "sqrshl v16.2d, v27.2d, v14.2d", 0x4EEE5F70U, "SQRSHL: 0x0E205C00 | 16 | 27<<5 | 14<<16 | Q<<30 | 3<<22 (size)" },
	{ "sqrshl d17, d28, d15", 0x5EEF5F91U, "SQRSHL: 0x0E205C00 | 0x50000000 (scalar) | 17 | 28<<5 | 15<<16 | 3<<22 (size)" },
	{ "uqrshl v18.8b, v29.8b, v0.8b", 0x2E205FB2U, "UQRSHL: 0x2E205C00 | 18 | 29<<5 | 0<<16" },
	{ "uqrshl v19.2d, v30.2d, v1.2d", 0x6EE15FD3U, "UQRSHL: 0x2E205C00 | 19 | 30<<5 | 1<<16 | Q<<30 | 3<<22 (size)" },
	{ "uqrshl d20, d31, d2", 0x7EE25FF4U, "UQRSHL: 0x2E205C00 | 0x50000000 (scalar) | 20 | 31<<5 | 2<<16 | 3<<22 (size)" },
	{ "smax v21.8b, v0.8b, v3.8b", 0x0E236415U, "SMAX: 0x0E206400 | 21 | 0<<5 | 3<<16" },
	{ "smax v22.4s, v1.4s, v4.4s", 0x4EA46436U, "SMAX: 0x0E206400 | 22 | 1<<5 | 4<<16 | Q<<30 | 2<<22 (size)" },
	{ "umax v23.8b, v2.8b, v5.8b", 0x2E256457U, "UMAX: 0x2E206400 | 23 | 2<<5 | 5<<16" },
	{ "umax v24.4s, v3.4s, v6.4s", 0x6EA66478U, "UMAX: 0x2E206400 | 24 | 3<<5 | 6<<16 | Q<<30 | 2<<22 (size)" },
	{ "smin v25.8b, v4.8b, v7.8b", 0x0E276C99U, "SMIN: 0x0E206C00 | 25 | 4<<5 | 7<<16" },
	{ "smin v26.4s, v5.4s, v8.4s", 0x4EA86CBAU, "SMIN: 0x0E206C00 | 26 | 5<<5 | 8<<16 | Q<<30 | 2<<22 (size)" },
	{ "umin v27.8b, v6.8b, v9.8b", 0x2E296CDBU, "UMIN: 0x2E206C00 | 27 | 6<<5 | 9<<16" },
	{ "umin v28.4s, v7.4s, v10.4s", 0x6EAA6CFCU, "UMIN: 0x2E206C00 | 28 | 7<<5 | 10<<16 | Q<<30 | 2<<22 (size)" },
	{ "sabd v29.8b, v8.8b, v11.8b", 0x0E2B751DU, "SABD: 0x0E207400 | 29 | 8<<5 | 11<<16" },
	{ "sabd v30.4s, v9.4s, v12.4s", 0x4EAC753EU, "SABD: 0x0E207400 | 30 | 9<<5 | 12<<16 | Q<<30 | 2<<22 (size)" },
	{ "uabd v31.8b, v10.8b, v13.8b", 0x2E2D755FU, "UABD: 0x2E207400 | 31 | 10<<5 | 13<<16" },
	{ "uabd v0.4s, v11.4s, v14.4s", 0x6EAE7560U, "UABD: 0x2E207400 | 0 | 11<<5 | 14<<16 | Q<<30 | 2<<22 (size)" },
	{ "saba v1.8b, v12.8b, v15.8b", 0x0E2F7D81U, "SABA: 0x0E207C00 | 1 | 12<<5 | 15<<16" },
	{ "saba v2.4s, v13.4s, v0.4s", 0x4EA07DA2U, "SABA: 0x0E207C00 | 2 | 13<<5 | 0<<16 | Q<<30 | 2<<22 (size)" },
	{ "uaba v3.8b, v14.8b, v1.8b", 0x2E217DC3U, "UABA: 0x2E207C00 | 3 | 14<<5 | 1<<16" },
	{ "uaba v4.4s, v15.4s, v2.4s", 0x6EA27DE4U, "UABA: 0x2E207C00 | 4 | 15<<5 | 2<<16 | Q<<30 | 2<<22 (size)" },
	{ "add v5.8b, v16.8b, v3.8b", 0x0E238605U, "ADD: 0x0E208400 | 5 | 16<<5 | 3<<16" },
	{ "add v6.2d, v17.2d, v4.2d", 0x4EE48626U, "ADD: 0x0E208400 | 6 | 17<<5 | 4<<16 | Q<<30 | 3<<22 (size)" },
	{ "add d7, d18, d5", 0x5EE58647U, "ADD: 0x0E208400 | 0x50000000 (scalar) | 7 | 18<<5 | 5<<16 | 3<<22 (size)" },
	{ "sub v8.8b, v19.8b, v6.8b", 0x2E268668U, "SUB: 0x2E208400 | 8 | 19<<5 | 6<<16" },
	{ "sub v9.2d, v20.2d, v7.2d", 0x6EE78689U, "SUB: 0x2E208400 | 9 | 20<<5 | 7<<16 | Q<<30 | 3<<22 (size)" },
	{ "sub d10, d21, d8", 0x7EE886AAU, "SUB: 0x2E208400 | 0x50000000 (scalar) | 10 | 21<<5 | 8<<16 | 3<<22 (size)" },
	{ "mla v11.8b, v22.8b, v9.8b", 0x0E2996CBU, "MLA: 0x0E209400 | 11 | 22<<5 | 9<<16" },
	{ "mla v12.4s, v23.4s, v10.4s", 0x4EAA96ECU, "MLA: 0x0E209400 | 12 | 23<<5 | 10<<16 | Q<<30 | 2<<22 (size)" },
	{ "mls v13.8b, v24.8b, v11.8b", 0x2E2B970DU, "MLS: 0x2E209400 | 13 | 24<<5 | 11<<16" },
	{ "mls v14.4s, v25.4s, v12.4s", 0x6EAC972EU, "MLS: 0x2E209400 | 14 | 25<<5 | 12<<16 | Q<<30 | 2<<22 (size)" },
	{ "mul v15.8b, v26.8b, v13.8b", 0x0E2D9F4FU, "MUL: 0x0E209C00 | 15 | 26<<5 | 13<<16" },
	{ "mul v16.4s, v27.4s, v14.4s", 0x4EAE9F70U, "MUL: 0x0E209C00 | 16 | 27<<5 | 14<<16 | Q<<30 | 2<<22 (size)" },
	{ "pmul v17.8b, v28.8b, v15.8b", 0x2E2F9F91U, "PMUL: 0x2E209C00 | 17 | 28<<5 | 15<<16" },
	{ "pmul v18.16b, v29.16b, v0.16b", 0x6E209FB2U, "PMUL: 0x2E209C00 | 18 | 29<<5 | 0<<16 | Q<<30" },
	{ "smaxp v19.8b, v30.8b, v1.8b", 0x0E21A7D3U, "SMAXP: 0x0E20A400 | 19 | 30<<5 | 1<<16" },
	{ "smaxp v20.4s, v31.4s, v2.4s", 0x4EA2A7F4U, "SMAXP: 0x0E20A400 | 20 | 31<<5 | 2<<16 | Q<<30 | 2<<22 (size)" },
	{ "umaxp v21.8b, v0.8b, v3.8b", 0x2E23A415U, "UMAXP: 0x2E20A400 | 21 | 0<<5 | 3<<16" },
	{ "umaxp v22.4s, v1.4s, v4.4s", 0x6EA4A436U, "UMAXP: 0x2E20A400 | 22 | 1<<5 | 4<<16 | Q<<30 | 2<<22 (size)" },
	{ "sminp v23.8b, v2.8b, v5.8b", 0x0E25AC57U, "SMINP: 0x0E20AC00 | 23 | 2<<5 | 5<<16" },
	{ "sminp v24.4s, v3.4s, v6.4s", 0x4EA6AC78U, "SMINP: 0x0E20AC00 | 24 | 3<<5 | 6<<16 | Q<<30 | 2<<22 (size)" },
	{ "uminp v25.8b, v4.8b, v7.8b", 0x2E27AC99U, "UMINP: 0x2E20AC00 | 25 | 4<<5 | 7<<16" },
	{ "uminp v26.4s, v5.4s, v8.4s", 0x6EA8ACBAU, "UMINP: 0x2E20AC00 | 26 | 5<<5 | 8<<16 | Q<<30 | 2<<22 (size)" },
	{ "sqdmulh v27.4h, v6.4h, v9.4h", 0x0E69B4DBU, "SQDMULH: 0x0E20B400 | 27 | 6<<5 | 9<<16 | 1<<22 (size)" },
	{ "sqdmulh v28.4s, v7.4s, v10.4s", 0x4EAAB4FCU, "SQDMULH: 0x0E20B400 | 28 | 7<<5 | 10<<16 | Q<<30 | 2<<22 (size)" },
	{ "sqdmulh s29, s8, s11", 0x5EABB51DU, "SQDMULH: 0x0E20B400 | 0x50000000 (scalar) | 29 | 8<<5 | 11<<16 | 2<<22 (size)" },
	{ "sqrdmulh v30.4h, v9.4h, v12.4h", 0x2E6CB53EU, "SQRDMULH: 0x2E20B400 | 30 | 9<<5 | 12<<16 | 1<<22 (size)" },
	{ "sqrdmulh v31.4s, v10.4s, v13.4s", 0x6EADB55FU, "SQRDMULH: 0x2E20B400 | 31 | 10<<5 | 13<<16 | Q<<30 | 2<<22 (size)" },
	{ "sqrdmulh s0, s11, s14", 0x7EAEB560U, "SQRDMULH: 0x2E20B400 | 0x50000000 (scalar) | 0 | 11<<5 | 14<<16 | 2<<22 (size)" },
	{ "addp v1.8b, v12.8b, v15.8b", 0x0E2FBD81U, "ADDP: 0x0E20BC00 | 1 | 12<<5 | 15<<16" },
	{ "addp v2.2d, v13.2d, v0.2d", 0x4EE0BDA2U, "ADDP: 0x0E20BC00 | 2 | 13<<5 | 0<<16 | Q<<30 | 3<<22 (size)" },
	{ "and v3.8b, v14.8b, v1.8b", 0x0E211DC3U, "AND: 0x0E201C00 | 3 | 14<<5 | 1<<16" },
	{ "and v4.16b, v15.16b, v2.16b", 0x4E221DE4U, "AND: 0x0E201C00 | 4 | 15<<5 | 2<<16 | Q<<30" },
	{ "bic v5.8b, v16.8b, v3.8b", 0x0E631E05U, "BIC: 0x0E601C00 | 5 | 16<<5 | 3<<16" },
	{ "bic v6.16b, v17.16b, v4.16b", 0x4E641E26U, "BIC: 0x0E601C00 | 6 | 17<<5 | 4<<16 | Q<<30" },
	{ "orr v7.8b, v18.8b, v5.8b", 0x0EA51E47U, "ORR: 0x0EA01C00 | 7 | 18<<5 | 5<<16" },
	{ "orr v8.16b, v19.16b, v6.16b", 0x4EA61E68U, "ORR: 0x0EA01C00 | 8 | 19<<5 | 6<<16 | Q<<30" },
	{ "orn v9.8b, v20.8b, v7.8b", 0x0EE71E89U, "ORN: 0x0EE01C00 | 9 | 20<<5 | 7<<16" },
	{ "orn v10.16b, v21.16b, v8.16b", 0x4EE81EAAU, "ORN: 0x0EE01C00 | 10 | 21<<5 | 8<<16 | Q<<30" },
	{ "eor v11.8b, v22.8b, v9.8b", 0x2E291ECBU, "EOR: 0x2E201C00 | 11 | 22<<5 | 9<<16" },
	{ "eor v12.16b, v23.16b, v10.16b", 0x6E2A1EECU, "EOR: 0x2E201C00 | 12 | 23<<5 | 10<<16 | Q<<30" },
	{ "bsl v13.8b, v24.8b, v11.8b", 0x2E6B1F0DU, "BSL: 0x2E601C00 | 13 | 24<<5 | 11<<16" },
	{ "bsl v14.16b, v25.16b, v12.16b", 0x6E6C1F2EU, "BSL: 0x2E601C00 | 14 | 25<<5 | 12<<16 | Q<<30" },
	{ "bit v15.8b, v26.8b, v13.8b", 0x2EAD1F4FU, "BIT: 0x2EA01C00 | 15 | 26<<5 | 13<<16" },
	{ "bit v16.16b, v27.16b, v14.16b", 0x6EAE1F70U, "BIT: 0x2EA01C00 | 16 | 27<<5 | 14<<16 | Q<<30" },
	{ "bif v17.8b, v28.8b, v15.8b", 0x2EEF1F91U, "BIF: 0x2EE01C00 | 17 | 28<<5 | 15<<16" },
	{ "bif v18.16b, v29.16b, v0.16b", 0x6EE01FB2U, "BIF: 0x2EE01C00 | 18 | 29<<5 | 0<<16 | Q<<30" },
	{ "mov v19.8b, v30.8b", 0x0EBE1FD3U, "MOV: 0x0EA01C00 | 19 | 30<<16 | 30<<5" },
	{ "mov v20.16b, v31.16b", 0x4EBF1FF4U, "MOV: 0x0EA01C00 | 20 | 31<<16 | 31<<5 | Q<<30" },
	{ "rev64 v21.8b, v0.8b", 0x0E200815U, "REV64: 0x0E200800 | 21 | 0<<5" },
	{ "rev64 v22.4s, v1.4s", 0x4EA00836U, "REV64: 0x0E200800 | 22 | 1<<5 | Q<<30 | 2<<22 (size)" },
	{ "rev16 v23.8b, v2.8b", 0x0E201857U, "REV16: 0x0E201800 | 23 | 2<<5" },
	{ "rev16 v24.16b, v3.16b", 0x4E201878U, "REV16: 0x0E201800 | 24 | 3<<5 | Q<<30" },
	{ "rev32 v25.8b, v4.8b", 0x2E200899U, "REV32: 0x2E200800 | 25 | 4<<5" },
	{ "rev32 v26.8h, v5.8h", 0x6E6008BAU, "REV32: 0x2E200800 | 26 | 5<<5 | Q<<30 | 1<<22 (size)" },
	{ "saddlp v27.4h, v6.8b", 0x0E2028DBU, "SADDLP: 0x0E202800 | 27 | 6<<5" },
	{ "saddlp v28.2d, v7.4s", 0x4EA028FCU, "SADDLP: 0x0E202800 | 28 | 7<<5 | Q<<30 | 2<<22 (size)" },
	{ "uaddlp v29.4h, v8.8b", 0x2E20291DU, "UADDLP: 0x2E202800 | 29 | 8<<5" },
	{ "uaddlp v30.2d, v9.4s", 0x6EA0293EU, "UADDLP: 0x2E202800 | 30 | 9<<5 | Q<<30 | 2<<22 (size)" },
	{ "suqadd v31.8b, v10.8b", 0x0E20395FU, "SUQADD: 0x0E203800 | 31 | 10<<5" },
	{ "suqadd v0.2d, v11.2d", 0x4EE03960U, "SUQADD: 0x0E203800 | 0 | 11<<5 | Q<<30 | 3<<22 (size)" },
	{ "suqadd d1, d12", 0x5EE03981U, "SUQADD: 0x0E203800 | 0x50000000 (scalar) | 1 | 12<<5 | 3<<22 (size)" },
	{ "usqadd v2.8b, v13.8b", 0x2E2039A2U, "USQADD: 0x2E203800 | 2 | 13<<5" },
	{ "usqadd v3.2d, v14.2d", 0x6EE039C3U, "USQADD: 0x2E203800 | 3 | 14<<5 | Q<<30 | 3<<22 (size)" },
	{ "usqadd d4, d15", 0x7EE039E4U, "USQADD: 0x2E203800 | 0x50000000 (scalar) | 4 | 15<<5 | 3<<22 (size)" },
	{ "cls v5.8b, v16.8b", 0x0E204A05U, "CLS: 0x0E204800 | 5 | 16<<5" },
	{ "cls v6.4s, v17.4s", 0x4EA04A26U, "CLS: 0x0E204800 | 6 | 17<<5 | Q<<30 | 2<<22 (size)" },
	{ "clz v7.8b, v18.8b", 0x2E204A47U, "CLZ: 0x2E204800 | 7 | 18<<5" },
	{ "clz v8.4s, v19.4s", 0x6EA04A68U, "CLZ: 0x2E204800 | 8 | 19<<5 | Q<<30 | 2<<22 (size)" },
	{ "cnt v9.8b, v20.8b", 0x0E205A89U, "CNT: 0x0E205800 | 9 | 20<<5" },
	{ "cnt v10.16b, v21.16b", 0x4E205AAAU, "CNT: 0x0E205800 | 10 | 21<<5 | Q<<30" },
	{ "mvn v11.8b, v22.8b", 0x2E205ACBU, "MVN: 0x2E205800 | 11 | 22<<5" },
	{ "mvn v12.16b, v23.16b", 0x6E205AECU, "MVN: 0x2E205800 | 12 | 23<<5 | Q<<30" },
	{ "not v13.8b, v24.8b", 0x2E205B0DU, "NOT: 0x2E205800 | 13 | 24<<5" },
	{ "not v14.16b, v25.16b", 0x6E205B2EU, "NOT: 0x2E205800 | 14 | 25<<5 | Q<<30" },
	{ "rbit v15.8b, v26.8b", 0x2E605B4FU, "RBIT: 0x2E605800 | 15 | 26<<5" },
	{ "rbit v16.16b, v27.16b", 0x6E605B70U, "RBIT: 0x2E605800 | 16 | 27<<5 | Q<<30" },
	{ "sadalp v17.4h, v28.8b", 0x0E206B91U, "SADALP: 0x0E206800 | 17 | 28<<5" },
	{ "sadalp v18.2d, v29.4s", 0x4EA06BB2U, "SADALP: 0x0E206800 | 18 | 29<<5 | Q<<30 | 2<<22 (size)" },
	{ "uadalp v19.4h, v30.8b", 0x2E206BD3U, "UADALP: 0x2E206800 | 19 | 30<<5" },
	{ "uadalp v20.2d, v31.4s", 0x6EA06BF4U, "UADALP: 0x2E206800 | 20 | 31<<5 | Q<<30 | 2<<22 (size)" },
	{ "sqabs v21.8b, v0.8b", 0x0E207815U, "SQABS: 0x0E207800 | 21 | 0<<5" },
	{ "sqabs v22.2d, v1.2d", 0x4EE07836U, "SQABS: 0x0E207800 | 22 | 1<<5 | Q<<30 | 3<<22 (size)" },
	{ "sqabs d23, d2", 0x5EE07857U, "SQABS: 0x0E207800 | 0x50000000 (scalar) | 23 | 2<<5 | 3<<22 (size)" },
	{ "sqneg v24.8b, v3.8b", 0x2E207878U, "SQNEG: 0x2E207800 | 24 | 3<<5" },
	{ "sqneg v25.2d, v4.2d", 0x6EE07899U, "SQNEG: 0x2E207800 | 25 | 4<<5 | Q<<30 | 3<<22 (size)" },
	{ "sqneg d26, d5", 0x7EE078BAU, "SQNEG: 0x2E207800 | 0x50000000 (scalar) | 26 | 5<<5 | 3<<22 (size)" },
	{ "cmgt v27.8b, v6.8b, #0", 0x0E2088DBU, "CMGT: 0x0E208800 | 27 | 6<<5" },
	{ "cmgt v28.2d, v7.2d, #0", 0x4EE088FCU, "CMGT: 0x0E208800 | 28 | 7<<5 | Q<<30 | 3<<22 (size)" },
	{ "cmgt d29, d8, #0", 0x5EE0891DU, "CMGT: 0x0E208800 | 0x50000000 (scalar) | 29 | 8<<5 | 3<<22 (size)" },
	{ "cmge v30.8b, v9.8b, #0", 0x2E20893EU, "CMGE: 0x2E208800 | 30 | 9<<5" },
	{ "cmge v31.2d, v10.2d, #0", 0x6EE0895FU, "CMGE: 0x2E208800 | 31 | 10<<5 | Q<<30 | 3<<22 (size)" },
	{ "cmge d0, d11, #0", 0x7EE08960U, "CMGE: 0x2E208800 | 0x50000000 (scalar) | 0 | 11<<5 | 3<<22 (size)" },
	{ "cmeq v1.8b, v12.8b, #0", 0x0E209981U, "CMEQ: 0x0E209800 | 1 | 12<<5" },
	{ "cmeq v2.2d, v13.2d, #0", 0x4EE099A2U, "CMEQ: 0x0E209800 | 2 | 13<<5 | Q<<30 | 3<<22 (size)" },
	{ "cmeq d3, d14, #0", 0x5EE099C3U, "CMEQ: 0x0E209800 | 0x50000000 (scalar) | 3 | 14<<5 | 3<<22 (size)" },
	{ "cmle v4.8b, v15.8b, #0", 0x2E2099E4U, "CMLE: 0x2E209800 | 4 | 15<<5" },
	{ "cmle v5.2d, v16.2d, #0", 0x6EE09A05U, "CMLE: 0x2E209800 | 5 | 16<<5 | Q<<30 | 3<<22 (size)" },
	{ "cmle d6, d17, #0", 0x7EE09A26U, "CMLE: 0x2E209800 | 0x50000000 (scalar) | 6 | 17<<5 | 3<<22 (size)" },
	{ "cmlt v7.8b, v18.8b, #0", 0x0E20AA47U, "CMLT: 0x0E20A800 | 7 | 18<<5" },
	{ "cmlt v8.2d, v19.2d, #0", 0x4EE0AA68U, "CMLT: 0x0E20A800 | 8 | 19<<5 | Q<<30 | 3<<22 (size)" },
	{ "cmlt d9, d20, #0", 0x5EE0AA89U, "CMLT: 0x0E20A800 | 0x50000000 (scalar) | 9 | 20<<5 | 3<<22 (size)" },
	{ "abs v10.8b, v21.8b", 0x0E20BAAAU, "ABS: 0x0E20B800 | 10 | 21<<5" },
	{ "abs v11.2d, v22.2d", 0x4EE0BACBU, "ABS: 0x0E20B800 | 11 | 22<<5 | Q<<30 | 3<<22 (size)" },
	{ "abs d12, d23", 0x5EE0BAECU, "ABS: 0x0E20B800 | 0x50000000 (scalar) | 12 | 23<<5 | 3<<22 (size)" },
	{ "neg v13.8b, v24.8b", 0x2E20BB0DU, "NEG: 0x2E20B800 | 13 | 24<<5" },
	{ "neg v14.2d, v25.2d", 0x6EE0BB2EU, "NEG: 0x2E20B800 | 14 | 25<<5 | Q<<30 | 3<<22 (size)" },
	{ "neg d15, d26", 0x7EE0BB4FU, "NEG: 0x2E20B800 | 0x50000000 (scalar) | 15 | 26<<5 | 3<<22 (size)" },
	{ "xtn v16.8b, v27.8h", 0x0E212B70U, "XTN: 0x0E212800 | 16 | 27<<5" },
	{ "xtn v17.2s, v28.2d", 0x0EA12B91U, "XTN: 0x0E212800 | 17 | 28<<5 | 2<<22 (size)" },
	{ "xtn2 v18.4s, v29.2d", 0x4EA12BB2U, "XTN2: 0x0E212800 | 18 | 29<<5 | Q<<30 | 2<<22 (size)" },
	{ "sqxtun v19.8b, v30.8h", 0x2E212BD3U, "SQXTUN: 0x2E212800 | 19 | 30<<5" },
	{ "sqxtun v20.2s, v31.2d", 0x2EA12BF4U, "SQXTUN: 0x2E212800 | 20 | 31<<5 | 2<<22 (size)" },
	{ "sqxtun2 v21.4s, v0.2d", 0x6EA12815U, "SQXTUN2: 0x2E212800 | 21 | 0<<5 | Q<<30 | 2<<22 (size)" },
	{ "sqxtun s22, d1", 0x7EA12836U, "SQXTUN: 0x2E212800 | 0x50000000 (scalar) | 22 | 1<<5 | 2<<22 (size)" },
	{ "sqxtn v23.8b, v2.8h", 0x0E214857U, "SQXTN: 0x0E214800 | 23 | 2<<5" },
	{ "sqxtn v24.2s, v3.2d", 0x0EA14878U, "SQXTN: 0x0E214800 | 24 | 3<<5 | 2<<22 (size)" },
	{ "sqxtn2 v25.4s, v4.2d", 0x4EA14899U, "SQXTN2: 0x0E214800 | 25 | 4<<5 | Q<<30 | 2<<22 (size)" },
	{ "sqxtn s26, d5", 0x5EA148BAU, "SQXTN: 0x0E214800 | 0x50000000 (scalar) | 26 | 5<<5 | 2<<22 (size)" },
	{ "uqxtn v27.8b, v6.8h", 0x2E2148DBU, "UQXTN: 0x2E214800 | 27 | 6<<5" },
	{ "uqxtn v28.2s, v7.2d", 0x2EA148FCU, "UQXTN: 0x2E214800 | 28 | 7<<5 | 2<<22 (size)" },
	{ "uqxtn2 v29.4s, v8.2d", 0x6EA1491DU, "UQXTN2: 0x2E214800 | 29 | 8<<5 | Q<<30 | 2<<22 (size)" },
	{ "uqxtn s30, d9", 0x7EA1493EU, "UQXTN: 0x2E214800 | 0x50000000 (scalar) | 30 | 9<<5 | 2<<22 (size)" },
	{ "shll v31.8h, v10.8b, #8", 0x2E21395FU, "SHLL: 0x2E213800 | 31 | 10<<5" },
	{ "shll v0.2d, v11.2s, #32", 0x2EA13960U, "SHLL: 0x2E213800 | 0 | 11<<5 | 2<<22 (size)" },
	{ "shll2 v1.2d, v12.4s, #32", 0x6EA13981U, "SHLL2: 0x2E213800 | 1 | 12<<5 | Q<<30 | 2<<22 (size)" },
	{ "saddlv h2, v13.8b", 0x0E3039A2U, "SADDLV: 0x0E303800 | 2 | 13<<5" },
	{ "saddlv d3, v14.4s", 0x4EB039C3U, "SADDLV: 0x0E303800 | 3 | 14<<5 | Q<<30 | 2<<22 (size)" },
	{ "uaddlv h4, v15.8b", 0x2E3039E4U, "UADDLV: 0x2E303800 | 4 | 15<<5" },
	{ "uaddlv d5, v16.4s", 0x6EB03A05U, "UADDLV: 0x2E303800 | 5 | 16<<5 | Q<<30 | 2<<22 (size)" },
	{ "smaxv b6, v17.8b", 0x0E30AA26U, "SMAXV: 0x0E30A800 | 6 | 17<<5" },
	{ "smaxv s7, v18.4s", 0x4EB0AA47U, "SMAXV: 0x0E30A800 | 7 | 18<<5 | Q<<30 | 2<<22 (size)" },
	{ "umaxv b8, v19.8b", 0x2E30AA68U, "UMAXV: 0x2E30A800 | 8 | 19<<5" },
	{ "umaxv s9, v20.4s", 0x6EB0AA89U, "UMAXV: 0x2E30A800 | 9 | 20<<5 | Q<<30 | 2<<22 (size)" },
	{ "sminv b10, v21.8b", 0x0E31AAAAU, "SMINV: 0x0E31A800 | 10 | 21<<5" },
	{ "sminv s11, v22.4s", 0x4EB1AACBU, "SMINV: 0x0E31A800 | 11 | 22<<5 | Q<<30 | 2<<22 (size)" },
	{ "uminv b12, v23.8b", 0x2E31AAECU, "UMINV: 0x2E31A800 | 12 | 23<<5" },
	{ "uminv s13, v24.4s", 0x6EB1AB0DU, "UMINV: 0x2E31A800 | 13 | 24<<5 | Q<<30 | 2<<22 (size)" },
	{ "addv b14, v25.8b", 0x0E31BB2EU, "ADDV: 0x0E31B800 | 14 | 25<<5" },
	{ "addv s15, v26.4s", 0x4EB1BB4FU, "ADDV: 0x0E31B800 | 15 | 26<<5 | Q<<30 | 2<<22 (size)" },
	{ "addp d16, v27.2d", 0x5EF1BB70U, "ADDP: 0x5EF1B800 | 16 | 27<<5" }
};

/*
 * The vector instructions of three different shapes: long, wide and high-narrowing ones.  The fields are those of the integer
 * instructions; a long form and its second half differ in Q only.
 */
static const struct a64_vector vec_long_vectors[] = {
	{ "saddl v17.8h, v28.8b, v15.8b", 0x0E2F0391U, "SADDL: 0x0E200000 | 17 | 28<<5 | 15<<16" },
	{ "saddl v18.2d, v29.2s, v0.2s", 0x0EA003B2U, "SADDL: 0x0E200000 | 18 | 29<<5 | 0<<16 | 2<<22 (size)" },
	{ "saddl2 v19.2d, v30.4s, v1.4s", 0x4EA103D3U, "SADDL2: 0x0E200000 | 19 | 30<<5 | 1<<16 | Q<<30 | 2<<22 (size)" },
	{ "uaddl v20.8h, v31.8b, v2.8b", 0x2E2203F4U, "UADDL: 0x2E200000 | 20 | 31<<5 | 2<<16" },
	{ "uaddl v21.2d, v0.2s, v3.2s", 0x2EA30015U, "UADDL: 0x2E200000 | 21 | 0<<5 | 3<<16 | 2<<22 (size)" },
	{ "uaddl2 v22.2d, v1.4s, v4.4s", 0x6EA40036U, "UADDL2: 0x2E200000 | 22 | 1<<5 | 4<<16 | Q<<30 | 2<<22 (size)" },
	{ "saddw v23.8h, v2.8h, v5.8b", 0x0E251057U, "SADDW: 0x0E201000 | 23 | 2<<5 | 5<<16" },
	{ "saddw v24.2d, v3.2d, v6.2s", 0x0EA61078U, "SADDW: 0x0E201000 | 24 | 3<<5 | 6<<16 | 2<<22 (size)" },
	{ "saddw2 v25.2d, v4.2d, v7.4s", 0x4EA71099U, "SADDW2: 0x0E201000 | 25 | 4<<5 | 7<<16 | Q<<30 | 2<<22 (size)" },
	{ "uaddw v26.8h, v5.8h, v8.8b", 0x2E2810BAU, "UADDW: 0x2E201000 | 26 | 5<<5 | 8<<16" },
	{ "uaddw v27.2d, v6.2d, v9.2s", 0x2EA910DBU, "UADDW: 0x2E201000 | 27 | 6<<5 | 9<<16 | 2<<22 (size)" },
	{ "uaddw2 v28.2d, v7.2d, v10.4s", 0x6EAA10FCU, "UADDW2: 0x2E201000 | 28 | 7<<5 | 10<<16 | Q<<30 | 2<<22 (size)" },
	{ "ssubl v29.8h, v8.8b, v11.8b", 0x0E2B211DU, "SSUBL: 0x0E202000 | 29 | 8<<5 | 11<<16" },
	{ "ssubl v30.2d, v9.2s, v12.2s", 0x0EAC213EU, "SSUBL: 0x0E202000 | 30 | 9<<5 | 12<<16 | 2<<22 (size)" },
	{ "ssubl2 v31.2d, v10.4s, v13.4s", 0x4EAD215FU, "SSUBL2: 0x0E202000 | 31 | 10<<5 | 13<<16 | Q<<30 | 2<<22 (size)" },
	{ "usubl v0.8h, v11.8b, v14.8b", 0x2E2E2160U, "USUBL: 0x2E202000 | 0 | 11<<5 | 14<<16" },
	{ "usubl v1.2d, v12.2s, v15.2s", 0x2EAF2181U, "USUBL: 0x2E202000 | 1 | 12<<5 | 15<<16 | 2<<22 (size)" },
	{ "usubl2 v2.2d, v13.4s, v0.4s", 0x6EA021A2U, "USUBL2: 0x2E202000 | 2 | 13<<5 | 0<<16 | Q<<30 | 2<<22 (size)" },
	{ "ssubw v3.8h, v14.8h, v1.8b", 0x0E2131C3U, "SSUBW: 0x0E203000 | 3 | 14<<5 | 1<<16" },
	{ "ssubw v4.2d, v15.2d, v2.2s", 0x0EA231E4U, "SSUBW: 0x0E203000 | 4 | 15<<5 | 2<<16 | 2<<22 (size)" },
	{ "ssubw2 v5.2d, v16.2d, v3.4s", 0x4EA33205U, "SSUBW2: 0x0E203000 | 5 | 16<<5 | 3<<16 | Q<<30 | 2<<22 (size)" },
	{ "usubw v6.8h, v17.8h, v4.8b", 0x2E243226U, "USUBW: 0x2E203000 | 6 | 17<<5 | 4<<16" },
	{ "usubw v7.2d, v18.2d, v5.2s", 0x2EA53247U, "USUBW: 0x2E203000 | 7 | 18<<5 | 5<<16 | 2<<22 (size)" },
	{ "usubw2 v8.2d, v19.2d, v6.4s", 0x6EA63268U, "USUBW2: 0x2E203000 | 8 | 19<<5 | 6<<16 | Q<<30 | 2<<22 (size)" },
	{ "addhn v9.8b, v20.8h, v7.8h", 0x0E274289U, "ADDHN: 0x0E204000 | 9 | 20<<5 | 7<<16" },
	{ "addhn v10.2s, v21.2d, v8.2d", 0x0EA842AAU, "ADDHN: 0x0E204000 | 10 | 21<<5 | 8<<16 | 2<<22 (size)" },
	{ "addhn2 v11.4s, v22.2d, v9.2d", 0x4EA942CBU, "ADDHN2: 0x0E204000 | 11 | 22<<5 | 9<<16 | Q<<30 | 2<<22 (size)" },
	{ "raddhn v12.8b, v23.8h, v10.8h", 0x2E2A42ECU, "RADDHN: 0x2E204000 | 12 | 23<<5 | 10<<16" },
	{ "raddhn v13.2s, v24.2d, v11.2d", 0x2EAB430DU, "RADDHN: 0x2E204000 | 13 | 24<<5 | 11<<16 | 2<<22 (size)" },
	{ "raddhn2 v14.4s, v25.2d, v12.2d", 0x6EAC432EU, "RADDHN2: 0x2E204000 | 14 | 25<<5 | 12<<16 | Q<<30 | 2<<22 (size)" },
	{ "sabal v15.8h, v26.8b, v13.8b", 0x0E2D534FU, "SABAL: 0x0E205000 | 15 | 26<<5 | 13<<16" },
	{ "sabal v16.2d, v27.2s, v14.2s", 0x0EAE5370U, "SABAL: 0x0E205000 | 16 | 27<<5 | 14<<16 | 2<<22 (size)" },
	{ "sabal2 v17.2d, v28.4s, v15.4s", 0x4EAF5391U, "SABAL2: 0x0E205000 | 17 | 28<<5 | 15<<16 | Q<<30 | 2<<22 (size)" },
	{ "uabal v18.8h, v29.8b, v0.8b", 0x2E2053B2U, "UABAL: 0x2E205000 | 18 | 29<<5 | 0<<16" },
	{ "uabal v19.2d, v30.2s, v1.2s", 0x2EA153D3U, "UABAL: 0x2E205000 | 19 | 30<<5 | 1<<16 | 2<<22 (size)" },
	{ "uabal2 v20.2d, v31.4s, v2.4s", 0x6EA253F4U, "UABAL2: 0x2E205000 | 20 | 31<<5 | 2<<16 | Q<<30 | 2<<22 (size)" },
	{ "subhn v21.8b, v0.8h, v3.8h", 0x0E236015U, "SUBHN: 0x0E206000 | 21 | 0<<5 | 3<<16" },
	{ "subhn v22.2s, v1.2d, v4.2d", 0x0EA46036U, "SUBHN: 0x0E206000 | 22 | 1<<5 | 4<<16 | 2<<22 (size)" },
	{ "subhn2 v23.4s, v2.2d, v5.2d", 0x4EA56057U, "SUBHN2: 0x0E206000 | 23 | 2<<5 | 5<<16 | Q<<30 | 2<<22 (size)" },
	{ "rsubhn v24.8b, v3.8h, v6.8h", 0x2E266078U, "RSUBHN: 0x2E206000 | 24 | 3<<5 | 6<<16" },
	{ "rsubhn v25.2s, v4.2d, v7.2d", 0x2EA76099U, "RSUBHN: 0x2E206000 | 25 | 4<<5 | 7<<16 | 2<<22 (size)" },
	{ "rsubhn2 v26.4s, v5.2d, v8.2d", 0x6EA860BAU, "RSUBHN2: 0x2E206000 | 26 | 5<<5 | 8<<16 | Q<<30 | 2<<22 (size)" },
	{ "sabdl v27.8h, v6.8b, v9.8b", 0x0E2970DBU, "SABDL: 0x0E207000 | 27 | 6<<5 | 9<<16" },
	{ "sabdl v28.2d, v7.2s, v10.2s", 0x0EAA70FCU, "SABDL: 0x0E207000 | 28 | 7<<5 | 10<<16 | 2<<22 (size)" },
	{ "sabdl2 v29.2d, v8.4s, v11.4s", 0x4EAB711DU, "SABDL2: 0x0E207000 | 29 | 8<<5 | 11<<16 | Q<<30 | 2<<22 (size)" },
	{ "uabdl v30.8h, v9.8b, v12.8b", 0x2E2C713EU, "UABDL: 0x2E207000 | 30 | 9<<5 | 12<<16" },
	{ "uabdl v31.2d, v10.2s, v13.2s", 0x2EAD715FU, "UABDL: 0x2E207000 | 31 | 10<<5 | 13<<16 | 2<<22 (size)" },
	{ "uabdl2 v0.2d, v11.4s, v14.4s", 0x6EAE7160U, "UABDL2: 0x2E207000 | 0 | 11<<5 | 14<<16 | Q<<30 | 2<<22 (size)" },
	{ "smlal v1.8h, v12.8b, v15.8b", 0x0E2F8181U, "SMLAL: 0x0E208000 | 1 | 12<<5 | 15<<16" },
	{ "smlal v2.2d, v13.2s, v0.2s", 0x0EA081A2U, "SMLAL: 0x0E208000 | 2 | 13<<5 | 0<<16 | 2<<22 (size)" },
	{ "smlal2 v3.2d, v14.4s, v1.4s", 0x4EA181C3U, "SMLAL2: 0x0E208000 | 3 | 14<<5 | 1<<16 | Q<<30 | 2<<22 (size)" },
	{ "umlal v4.8h, v15.8b, v2.8b", 0x2E2281E4U, "UMLAL: 0x2E208000 | 4 | 15<<5 | 2<<16" },
	{ "umlal v5.2d, v16.2s, v3.2s", 0x2EA38205U, "UMLAL: 0x2E208000 | 5 | 16<<5 | 3<<16 | 2<<22 (size)" },
	{ "umlal2 v6.2d, v17.4s, v4.4s", 0x6EA48226U, "UMLAL2: 0x2E208000 | 6 | 17<<5 | 4<<16 | Q<<30 | 2<<22 (size)" },
	{ "sqdmlal v7.4s, v18.4h, v5.4h", 0x0E659247U, "SQDMLAL: 0x0E209000 | 7 | 18<<5 | 5<<16 | 1<<22 (size)" },
	{ "sqdmlal v8.2d, v19.2s, v6.2s", 0x0EA69268U, "SQDMLAL: 0x0E209000 | 8 | 19<<5 | 6<<16 | 2<<22 (size)" },
	{ "sqdmlal2 v9.2d, v20.4s, v7.4s", 0x4EA79289U, "SQDMLAL2: 0x0E209000 | 9 | 20<<5 | 7<<16 | Q<<30 | 2<<22 (size)" },
	{ "sqdmlal d10, s21, s8", 0x5EA892AAU, "SQDMLAL: 0x0E209000 | 0x50000000 (scalar) | 10 | 21<<5 | 8<<16 | 2<<22 (size)" },
	{ "smlsl v11.8h, v22.8b, v9.8b", 0x0E29A2CBU, "SMLSL: 0x0E20A000 | 11 | 22<<5 | 9<<16" },
	{ "smlsl v12.2d, v23.2s, v10.2s", 0x0EAAA2ECU, "SMLSL: 0x0E20A000 | 12 | 23<<5 | 10<<16 | 2<<22 (size)" },
	{ "smlsl2 v13.2d, v24.4s, v11.4s", 0x4EABA30DU, "SMLSL2: 0x0E20A000 | 13 | 24<<5 | 11<<16 | Q<<30 | 2<<22 (size)" },
	{ "umlsl v14.8h, v25.8b, v12.8b", 0x2E2CA32EU, "UMLSL: 0x2E20A000 | 14 | 25<<5 | 12<<16" },
	{ "umlsl v15.2d, v26.2s, v13.2s", 0x2EADA34FU, "UMLSL: 0x2E20A000 | 15 | 26<<5 | 13<<16 | 2<<22 (size)" },
	{ "umlsl2 v16.2d, v27.4s, v14.4s", 0x6EAEA370U, "UMLSL2: 0x2E20A000 | 16 | 27<<5 | 14<<16 | Q<<30 | 2<<22 (size)" },
	{ "sqdmlsl v17.4s, v28.4h, v15.4h", 0x0E6FB391U, "SQDMLSL: 0x0E20B000 | 17 | 28<<5 | 15<<16 | 1<<22 (size)" },
	{ "sqdmlsl v18.2d, v29.2s, v0.2s", 0x0EA0B3B2U, "SQDMLSL: 0x0E20B000 | 18 | 29<<5 | 0<<16 | 2<<22 (size)" },
	{ "sqdmlsl2 v19.2d, v30.4s, v1.4s", 0x4EA1B3D3U, "SQDMLSL2: 0x0E20B000 | 19 | 30<<5 | 1<<16 | Q<<30 | 2<<22 (size)" },
	{ "sqdmlsl d20, s31, s2", 0x5EA2B3F4U, "SQDMLSL: 0x0E20B000 | 0x50000000 (scalar) | 20 | 31<<5 | 2<<16 | 2<<22 (size)" },
	{ "smull v21.8h, v0.8b, v3.8b", 0x0E23C015U, "SMULL: 0x0E20C000 | 21 | 0<<5 | 3<<16" },
	{ "smull v22.2d, v1.2s, v4.2s", 0x0EA4C036U, "SMULL: 0x0E20C000 | 22 | 1<<5 | 4<<16 | 2<<22 (size)" },
	{ "smull2 v23.2d, v2.4s, v5.4s", 0x4EA5C057U, "SMULL2: 0x0E20C000 | 23 | 2<<5 | 5<<16 | Q<<30 | 2<<22 (size)" },
	{ "umull v24.8h, v3.8b, v6.8b", 0x2E26C078U, "UMULL: 0x2E20C000 | 24 | 3<<5 | 6<<16" },
	{ "umull v25.2d, v4.2s, v7.2s", 0x2EA7C099U, "UMULL: 0x2E20C000 | 25 | 4<<5 | 7<<16 | 2<<22 (size)" },
	{ "umull2 v26.2d, v5.4s, v8.4s", 0x6EA8C0BAU, "UMULL2: 0x2E20C000 | 26 | 5<<5 | 8<<16 | Q<<30 | 2<<22 (size)" },
	{ "sqdmull v27.4s, v6.4h, v9.4h", 0x0E69D0DBU, "SQDMULL: 0x0E20D000 | 27 | 6<<5 | 9<<16 | 1<<22 (size)" },
	{ "sqdmull v28.2d, v7.2s, v10.2s", 0x0EAAD0FCU, "SQDMULL: 0x0E20D000 | 28 | 7<<5 | 10<<16 | 2<<22 (size)" },
	{ "sqdmull2 v29.2d, v8.4s, v11.4s", 0x4EABD11DU, "SQDMULL2: 0x0E20D000 | 29 | 8<<5 | 11<<16 | Q<<30 | 2<<22 (size)" },
	{ "sqdmull d30, s9, s12", 0x5EACD13EU, "SQDMULL: 0x0E20D000 | 0x50000000 (scalar) | 30 | 9<<5 | 12<<16 | 2<<22 (size)" },
	{ "pmull v31.8h, v10.8b, v13.8b", 0x0E2DE15FU, "PMULL: 0x0E20E000 | 31 | 10<<5 | 13<<16" },
	{ "pmull2 v0.8h, v11.16b, v14.16b", 0x4E2EE160U, "PMULL2: 0x0E20E000 | 0 | 11<<5 | 14<<16 | Q<<30" }
};

/*
 * The vector instructions by an indexed element and the shifts by an immediate, with sxtl and uxtl.  The index of a lane is
 * in H (bit 11), L (bit 21) and M (bit 20); a shift is (es + shift) or (2 * es - shift) in bits 22:16.
 */
static const struct a64_vector vec_elem_vectors[] = {
	{ "mla v1.4h, v12.4h, v15.h[7]", 0x2F7F0981U, "MLA: 0x2F000000 | 1 | 12<<5 | 1<<22 (size) | 0x3F0800 (RM_LANE)" },
	{ "mla v2.4s, v13.4s, v0.s[3]", 0x6FA009A2U, "MLA: 0x2F000000 | 2 | 13<<5 | Q<<30 | 2<<22 (size) | 0x200800 (RM_LANE)" },
	{ "mls v3.4h, v14.4h, v1.h[7]", 0x2F7149C3U, "MLS: 0x2F004000 | 3 | 14<<5 | 1<<22 (size) | 0x310800 (RM_LANE)" },
	{ "mls v4.4s, v15.4s, v2.s[3]", 0x6FA249E4U, "MLS: 0x2F004000 | 4 | 15<<5 | Q<<30 | 2<<22 (size) | 0x220800 (RM_LANE)" },
	{ "mul v5.4h, v16.4h, v3.h[7]", 0x0F738A05U, "MUL: 0x0F008000 | 5 | 16<<5 | 1<<22 (size) | 0x330800 (RM_LANE)" },
	{ "mul v6.4s, v17.4s, v4.s[3]", 0x4FA48A26U, "MUL: 0x0F008000 | 6 | 17<<5 | Q<<30 | 2<<22 (size) | 0x240800 (RM_LANE)" },
	{ "smlal v7.4s, v18.4h, v5.h[7]", 0x0F752A47U, "SMLAL: 0x0F002000 | 7 | 18<<5 | 1<<22 (size) | 0x350800 (RM_LANE)" },
	{ "smlal v8.2d, v19.2s, v6.s[3]", 0x0FA62A68U, "SMLAL: 0x0F002000 | 8 | 19<<5 | 2<<22 (size) | 0x260800 (RM_LANE)" },
	{ "smlal2 v9.2d, v20.4s, v7.s[3]", 0x4FA72A89U, "SMLAL2: 0x0F002000 | 9 | 20<<5 | Q<<30 | 2<<22 (size) | 0x270800 (RM_LANE)" },
	{ "umlal v10.4s, v21.4h, v8.h[7]", 0x2F782AAAU, "UMLAL: 0x2F002000 | 10 | 21<<5 | 1<<22 (size) | 0x380800 (RM_LANE)" },
	{ "umlal v11.2d, v22.2s, v9.s[3]", 0x2FA92ACBU, "UMLAL: 0x2F002000 | 11 | 22<<5 | 2<<22 (size) | 0x290800 (RM_LANE)" },
	{ "umlal2 v12.2d, v23.4s, v10.s[3]", 0x6FAA2AECU, "UMLAL2: 0x2F002000 | 12 | 23<<5 | Q<<30 | 2<<22 (size) | 0x2A0800 (RM_LANE)" },
	{ "sqdmlal v13.4s, v24.4h, v11.h[7]", 0x0F7B3B0DU, "SQDMLAL: 0x0F003000 | 13 | 24<<5 | 1<<22 (size) | 0x3B0800 (RM_LANE)" },
	{ "sqdmlal v14.2d, v25.2s, v12.s[3]", 0x0FAC3B2EU, "SQDMLAL: 0x0F003000 | 14 | 25<<5 | 2<<22 (size) | 0x2C0800 (RM_LANE)" },
	{ "sqdmlal2 v15.2d, v26.4s, v13.s[3]", 0x4FAD3B4FU, "SQDMLAL2: 0x0F003000 | 15 | 26<<5 | Q<<30 | 2<<22 (size) | 0x2D0800 (RM_LANE)" },
	{ "sqdmlal d16, s27, v14.s[3]", 0x5FAE3B70U, "SQDMLAL: 0x0F003000 | 0x50000000 (scalar) | 16 | 27<<5 | 2<<22 (size) | 0x2E0800 (RM_LANE)" },
	{ "smlsl v17.4s, v28.4h, v15.h[7]", 0x0F7F6B91U, "SMLSL: 0x0F006000 | 17 | 28<<5 | 1<<22 (size) | 0x3F0800 (RM_LANE)" },
	{ "smlsl v18.2d, v29.2s, v0.s[3]", 0x0FA06BB2U, "SMLSL: 0x0F006000 | 18 | 29<<5 | 2<<22 (size) | 0x200800 (RM_LANE)" },
	{ "smlsl2 v19.2d, v30.4s, v1.s[3]", 0x4FA16BD3U, "SMLSL2: 0x0F006000 | 19 | 30<<5 | Q<<30 | 2<<22 (size) | 0x210800 (RM_LANE)" },
	{ "umlsl v20.4s, v31.4h, v2.h[7]", 0x2F726BF4U, "UMLSL: 0x2F006000 | 20 | 31<<5 | 1<<22 (size) | 0x320800 (RM_LANE)" },
	{ "umlsl v21.2d, v0.2s, v3.s[3]", 0x2FA36815U, "UMLSL: 0x2F006000 | 21 | 0<<5 | 2<<22 (size) | 0x230800 (RM_LANE)" },
	{ "umlsl2 v22.2d, v1.4s, v4.s[3]", 0x6FA46836U, "UMLSL2: 0x2F006000 | 22 | 1<<5 | Q<<30 | 2<<22 (size) | 0x240800 (RM_LANE)" },
	{ "sqdmlsl v23.4s, v2.4h, v5.h[7]", 0x0F757857U, "SQDMLSL: 0x0F007000 | 23 | 2<<5 | 1<<22 (size) | 0x350800 (RM_LANE)" },
	{ "sqdmlsl v24.2d, v3.2s, v6.s[3]", 0x0FA67878U, "SQDMLSL: 0x0F007000 | 24 | 3<<5 | 2<<22 (size) | 0x260800 (RM_LANE)" },
	{ "sqdmlsl2 v25.2d, v4.4s, v7.s[3]", 0x4FA77899U, "SQDMLSL2: 0x0F007000 | 25 | 4<<5 | Q<<30 | 2<<22 (size) | 0x270800 (RM_LANE)" },
	{ "sqdmlsl d26, s5, v8.s[3]", 0x5FA878BAU, "SQDMLSL: 0x0F007000 | 0x50000000 (scalar) | 26 | 5<<5 | 2<<22 (size) | 0x280800 (RM_LANE)" },
	{ "smull v27.4s, v6.4h, v9.h[7]", 0x0F79A8DBU, "SMULL: 0x0F00A000 | 27 | 6<<5 | 1<<22 (size) | 0x390800 (RM_LANE)" },
	{ "smull v28.2d, v7.2s, v10.s[3]", 0x0FAAA8FCU, "SMULL: 0x0F00A000 | 28 | 7<<5 | 2<<22 (size) | 0x2A0800 (RM_LANE)" },
	{ "smull2 v29.2d, v8.4s, v11.s[3]", 0x4FABA91DU, "SMULL2: 0x0F00A000 | 29 | 8<<5 | Q<<30 | 2<<22 (size) | 0x2B0800 (RM_LANE)" },
	{ "umull v30.4s, v9.4h, v12.h[7]", 0x2F7CA93EU, "UMULL: 0x2F00A000 | 30 | 9<<5 | 1<<22 (size) | 0x3C0800 (RM_LANE)" },
	{ "umull v31.2d, v10.2s, v13.s[3]", 0x2FADA95FU, "UMULL: 0x2F00A000 | 31 | 10<<5 | 2<<22 (size) | 0x2D0800 (RM_LANE)" },
	{ "umull2 v0.2d, v11.4s, v14.s[3]", 0x6FAEA960U, "UMULL2: 0x2F00A000 | 0 | 11<<5 | Q<<30 | 2<<22 (size) | 0x2E0800 (RM_LANE)" },
	{ "sqdmull v1.4s, v12.4h, v15.h[7]", 0x0F7FB981U, "SQDMULL: 0x0F00B000 | 1 | 12<<5 | 1<<22 (size) | 0x3F0800 (RM_LANE)" },
	{ "sqdmull v2.2d, v13.2s, v0.s[3]", 0x0FA0B9A2U, "SQDMULL: 0x0F00B000 | 2 | 13<<5 | 2<<22 (size) | 0x200800 (RM_LANE)" },
	{ "sqdmull2 v3.2d, v14.4s, v1.s[3]", 0x4FA1B9C3U, "SQDMULL2: 0x0F00B000 | 3 | 14<<5 | Q<<30 | 2<<22 (size) | 0x210800 (RM_LANE)" },
	{ "sqdmull d4, s15, v2.s[3]", 0x5FA2B9E4U, "SQDMULL: 0x0F00B000 | 0x50000000 (scalar) | 4 | 15<<5 | 2<<22 (size) | 0x220800 (RM_LANE)" },
	{ "sqdmulh v5.4h, v16.4h, v3.h[7]", 0x0F73CA05U, "SQDMULH: 0x0F00C000 | 5 | 16<<5 | 1<<22 (size) | 0x330800 (RM_LANE)" },
	{ "sqdmulh v6.4s, v17.4s, v4.s[3]", 0x4FA4CA26U, "SQDMULH: 0x0F00C000 | 6 | 17<<5 | Q<<30 | 2<<22 (size) | 0x240800 (RM_LANE)" },
	{ "sqdmulh s7, s18, v5.s[3]", 0x5FA5CA47U, "SQDMULH: 0x0F00C000 | 0x50000000 (scalar) | 7 | 18<<5 | 2<<22 (size) | 0x250800 (RM_LANE)" },
	{ "sqrdmulh v8.4h, v19.4h, v6.h[7]", 0x0F76DA68U, "SQRDMULH: 0x0F00D000 | 8 | 19<<5 | 1<<22 (size) | 0x360800 (RM_LANE)" },
	{ "sqrdmulh v9.4s, v20.4s, v7.s[3]", 0x4FA7DA89U, "SQRDMULH: 0x0F00D000 | 9 | 20<<5 | Q<<30 | 2<<22 (size) | 0x270800 (RM_LANE)" },
	{ "sqrdmulh s10, s21, v8.s[3]", 0x5FA8DAAAU, "SQRDMULH: 0x0F00D000 | 0x50000000 (scalar) | 10 | 21<<5 | 2<<22 (size) | 0x280800 (RM_LANE)" },
	{ "fmla v11.2s, v22.2s, v9.s[3]", 0x0FA91ACBU, "FMLA: 0x0F801000 | 11 | 22<<5 | 0x290800 (RM_LANE)" },
	{ "fmla v12.2d, v23.2d, v10.d[1]", 0x4FCA1AECU, "FMLA: 0x0F801000 | 12 | 23<<5 | Q<<30 | 1<<22 (size) | 0xA0800 (RM_LANE)" },
	{ "fmla d13, d24, v11.d[1]", 0x5FCB1B0DU, "FMLA: 0x0F801000 | 0x50000000 (scalar) | 13 | 24<<5 | 1<<22 (size) | 0xB0800 (RM_LANE)" },
	{ "fmls v14.2s, v25.2s, v12.s[3]", 0x0FAC5B2EU, "FMLS: 0x0F805000 | 14 | 25<<5 | 0x2C0800 (RM_LANE)" },
	{ "fmls v15.2d, v26.2d, v13.d[1]", 0x4FCD5B4FU, "FMLS: 0x0F805000 | 15 | 26<<5 | Q<<30 | 1<<22 (size) | 0xD0800 (RM_LANE)" },
	{ "fmls d16, d27, v14.d[1]", 0x5FCE5B70U, "FMLS: 0x0F805000 | 0x50000000 (scalar) | 16 | 27<<5 | 1<<22 (size) | 0xE0800 (RM_LANE)" },
	{ "fmul v17.2s, v28.2s, v15.s[3]", 0x0FAF9B91U, "FMUL: 0x0F809000 | 17 | 28<<5 | 0x2F0800 (RM_LANE)" },
	{ "fmul v18.2d, v29.2d, v0.d[1]", 0x4FC09BB2U, "FMUL: 0x0F809000 | 18 | 29<<5 | Q<<30 | 1<<22 (size) | 0x800 (RM_LANE)" },
	{ "fmul d19, d30, v1.d[1]", 0x5FC19BD3U, "FMUL: 0x0F809000 | 0x50000000 (scalar) | 19 | 30<<5 | 1<<22 (size) | 0x10800 (RM_LANE)" },
	{ "fmulx v20.2s, v31.2s, v2.s[3]", 0x2FA29BF4U, "FMULX: 0x2F809000 | 20 | 31<<5 | 0x220800 (RM_LANE)" },
	{ "fmulx v21.2d, v0.2d, v3.d[1]", 0x6FC39815U, "FMULX: 0x2F809000 | 21 | 0<<5 | Q<<30 | 1<<22 (size) | 0x30800 (RM_LANE)" },
	{ "fmulx d22, d1, v4.d[1]", 0x7FC49836U, "FMULX: 0x2F809000 | 0x50000000 (scalar) | 22 | 1<<5 | 1<<22 (size) | 0x40800 (RM_LANE)" },
	{ "sshr v23.8b, v2.8b, #3", 0x0F0D0457U, "SSHR: 0x0F000400 | 23 | 2<<5 | 0xD0000 (SHR)" },
	{ "sshr v24.2d, v3.2d, #3", 0x4F7D0478U, "SSHR: 0x0F000400 | 24 | 3<<5 | Q<<30 | 0x7D0000 (SHR)" },
	{ "sshr d25, d4, #3", 0x5F7D0499U, "SSHR: 0x0F000400 | 0x50000000 (scalar) | 25 | 4<<5 | 0x7D0000 (SHR)" },
	{ "ushr v26.8b, v5.8b, #3", 0x2F0D04BAU, "USHR: 0x2F000400 | 26 | 5<<5 | 0xD0000 (SHR)" },
	{ "ushr v27.2d, v6.2d, #3", 0x6F7D04DBU, "USHR: 0x2F000400 | 27 | 6<<5 | Q<<30 | 0x7D0000 (SHR)" },
	{ "sshr v0.8b, v1.8b, #8", 0x0F080420U, "SSHR by the width: 0x0F000400 | 1<<5 | 0x80000 (SHR)" },
	{ "ushr v0.2d, v1.2d, #64", 0x6F400420U, "USHR by the width: 0x2F000400 | 1<<5 | Q<<30 | 0x400000 (SHR)" },
	{ "ushr d28, d7, #3", 0x7F7D04FCU, "USHR: 0x2F000400 | 0x50000000 (scalar) | 28 | 7<<5 | 0x7D0000 (SHR)" },
	{ "ssra v29.8b, v8.8b, #3", 0x0F0D151DU, "SSRA: 0x0F001400 | 29 | 8<<5 | 0xD0000 (SHR)" },
	{ "ssra v30.2d, v9.2d, #3", 0x4F7D153EU, "SSRA: 0x0F001400 | 30 | 9<<5 | Q<<30 | 0x7D0000 (SHR)" },
	{ "ssra d31, d10, #3", 0x5F7D155FU, "SSRA: 0x0F001400 | 0x50000000 (scalar) | 31 | 10<<5 | 0x7D0000 (SHR)" },
	{ "usra v0.8b, v11.8b, #3", 0x2F0D1560U, "USRA: 0x2F001400 | 0 | 11<<5 | 0xD0000 (SHR)" },
	{ "usra v1.2d, v12.2d, #3", 0x6F7D1581U, "USRA: 0x2F001400 | 1 | 12<<5 | Q<<30 | 0x7D0000 (SHR)" },
	{ "usra d2, d13, #3", 0x7F7D15A2U, "USRA: 0x2F001400 | 0x50000000 (scalar) | 2 | 13<<5 | 0x7D0000 (SHR)" },
	{ "srshr v3.8b, v14.8b, #3", 0x0F0D25C3U, "SRSHR: 0x0F002400 | 3 | 14<<5 | 0xD0000 (SHR)" },
	{ "srshr v4.2d, v15.2d, #3", 0x4F7D25E4U, "SRSHR: 0x0F002400 | 4 | 15<<5 | Q<<30 | 0x7D0000 (SHR)" },
	{ "srshr d5, d16, #3", 0x5F7D2605U, "SRSHR: 0x0F002400 | 0x50000000 (scalar) | 5 | 16<<5 | 0x7D0000 (SHR)" },
	{ "urshr v6.8b, v17.8b, #3", 0x2F0D2626U, "URSHR: 0x2F002400 | 6 | 17<<5 | 0xD0000 (SHR)" },
	{ "urshr v7.2d, v18.2d, #3", 0x6F7D2647U, "URSHR: 0x2F002400 | 7 | 18<<5 | Q<<30 | 0x7D0000 (SHR)" },
	{ "urshr d8, d19, #3", 0x7F7D2668U, "URSHR: 0x2F002400 | 0x50000000 (scalar) | 8 | 19<<5 | 0x7D0000 (SHR)" },
	{ "srsra v9.8b, v20.8b, #3", 0x0F0D3689U, "SRSRA: 0x0F003400 | 9 | 20<<5 | 0xD0000 (SHR)" },
	{ "srsra v10.2d, v21.2d, #3", 0x4F7D36AAU, "SRSRA: 0x0F003400 | 10 | 21<<5 | Q<<30 | 0x7D0000 (SHR)" },
	{ "srsra d11, d22, #3", 0x5F7D36CBU, "SRSRA: 0x0F003400 | 0x50000000 (scalar) | 11 | 22<<5 | 0x7D0000 (SHR)" },
	{ "ursra v12.8b, v23.8b, #3", 0x2F0D36ECU, "URSRA: 0x2F003400 | 12 | 23<<5 | 0xD0000 (SHR)" },
	{ "ursra v13.2d, v24.2d, #3", 0x6F7D370DU, "URSRA: 0x2F003400 | 13 | 24<<5 | Q<<30 | 0x7D0000 (SHR)" },
	{ "ursra d14, d25, #3", 0x7F7D372EU, "URSRA: 0x2F003400 | 0x50000000 (scalar) | 14 | 25<<5 | 0x7D0000 (SHR)" },
	{ "sri v15.8b, v26.8b, #3", 0x2F0D474FU, "SRI: 0x2F004400 | 15 | 26<<5 | 0xD0000 (SHR)" },
	{ "sri v16.2d, v27.2d, #3", 0x6F7D4770U, "SRI: 0x2F004400 | 16 | 27<<5 | Q<<30 | 0x7D0000 (SHR)" },
	{ "sri d17, d28, #3", 0x7F7D4791U, "SRI: 0x2F004400 | 0x50000000 (scalar) | 17 | 28<<5 | 0x7D0000 (SHR)" },
	{ "shl v18.8b, v29.8b, #5", 0x0F0D57B2U, "SHL: 0x0F005400 | 18 | 29<<5 | 0xD0000 (SHL)" },
	{ "shl v19.2d, v30.2d, #5", 0x4F4557D3U, "SHL: 0x0F005400 | 19 | 30<<5 | Q<<30 | 0x450000 (SHL)" },
	{ "shl d20, d31, #5", 0x5F4557F4U, "SHL: 0x0F005400 | 0x50000000 (scalar) | 20 | 31<<5 | 0x450000 (SHL)" },
	{ "sli v21.8b, v0.8b, #5", 0x2F0D5415U, "SLI: 0x2F005400 | 21 | 0<<5 | 0xD0000 (SHL)" },
	{ "sli v22.2d, v1.2d, #5", 0x6F455436U, "SLI: 0x2F005400 | 22 | 1<<5 | Q<<30 | 0x450000 (SHL)" },
	{ "sli d23, d2, #5", 0x7F455457U, "SLI: 0x2F005400 | 0x50000000 (scalar) | 23 | 2<<5 | 0x450000 (SHL)" },
	{ "sqshlu v24.8b, v3.8b, #5", 0x2F0D6478U, "SQSHLU: 0x2F006400 | 24 | 3<<5 | 0xD0000 (SHL)" },
	{ "sqshlu v25.2d, v4.2d, #5", 0x6F456499U, "SQSHLU: 0x2F006400 | 25 | 4<<5 | Q<<30 | 0x450000 (SHL)" },
	{ "sqshlu d26, d5, #5", 0x7F4564BAU, "SQSHLU: 0x2F006400 | 0x50000000 (scalar) | 26 | 5<<5 | 0x450000 (SHL)" },
	{ "sqshl v27.8b, v6.8b, #5", 0x0F0D74DBU, "SQSHL: 0x0F007400 | 27 | 6<<5 | 0xD0000 (SHL)" },
	{ "sqshl v28.2d, v7.2d, #5", 0x4F4574FCU, "SQSHL: 0x0F007400 | 28 | 7<<5 | Q<<30 | 0x450000 (SHL)" },
	{ "sqshl d29, d8, #5", 0x5F45751DU, "SQSHL: 0x0F007400 | 0x50000000 (scalar) | 29 | 8<<5 | 0x450000 (SHL)" },
	{ "uqshl v30.8b, v9.8b, #5", 0x2F0D753EU, "UQSHL: 0x2F007400 | 30 | 9<<5 | 0xD0000 (SHL)" },
	{ "uqshl v31.2d, v10.2d, #5", 0x6F45755FU, "UQSHL: 0x2F007400 | 31 | 10<<5 | Q<<30 | 0x450000 (SHL)" },
	{ "uqshl d0, d11, #5", 0x7F457560U, "UQSHL: 0x2F007400 | 0x50000000 (scalar) | 0 | 11<<5 | 0x450000 (SHL)" },
	{ "shrn v1.8b, v12.8h, #3", 0x0F0D8581U, "SHRN: 0x0F008400 | 1 | 12<<5 | 0xD0000 (SHR)" },
	{ "shrn v2.2s, v13.2d, #3", 0x0F3D85A2U, "SHRN: 0x0F008400 | 2 | 13<<5 | 0x3D0000 (SHR)" },
	{ "shrn2 v3.4s, v14.2d, #3", 0x4F3D85C3U, "SHRN2: 0x0F008400 | 3 | 14<<5 | Q<<30 | 0x3D0000 (SHR)" },
	{ "rshrn v4.8b, v15.8h, #3", 0x0F0D8DE4U, "RSHRN: 0x0F008C00 | 4 | 15<<5 | 0xD0000 (SHR)" },
	{ "rshrn v5.2s, v16.2d, #3", 0x0F3D8E05U, "RSHRN: 0x0F008C00 | 5 | 16<<5 | 0x3D0000 (SHR)" },
	{ "rshrn2 v6.4s, v17.2d, #3", 0x4F3D8E26U, "RSHRN2: 0x0F008C00 | 6 | 17<<5 | Q<<30 | 0x3D0000 (SHR)" },
	{ "sqshrun v7.8b, v18.8h, #3", 0x2F0D8647U, "SQSHRUN: 0x2F008400 | 7 | 18<<5 | 0xD0000 (SHR)" },
	{ "sqshrun v8.2s, v19.2d, #3", 0x2F3D8668U, "SQSHRUN: 0x2F008400 | 8 | 19<<5 | 0x3D0000 (SHR)" },
	{ "sqshrun2 v9.4s, v20.2d, #3", 0x6F3D8689U, "SQSHRUN2: 0x2F008400 | 9 | 20<<5 | Q<<30 | 0x3D0000 (SHR)" },
	{ "sqshrun s10, d21, #3", 0x7F3D86AAU, "SQSHRUN: 0x2F008400 | 0x50000000 (scalar) | 10 | 21<<5 | 0x3D0000 (SHR)" },
	{ "sqrshrun v11.8b, v22.8h, #3", 0x2F0D8ECBU, "SQRSHRUN: 0x2F008C00 | 11 | 22<<5 | 0xD0000 (SHR)" },
	{ "sqrshrun v12.2s, v23.2d, #3", 0x2F3D8EECU, "SQRSHRUN: 0x2F008C00 | 12 | 23<<5 | 0x3D0000 (SHR)" },
	{ "sqrshrun2 v13.4s, v24.2d, #3", 0x6F3D8F0DU, "SQRSHRUN2: 0x2F008C00 | 13 | 24<<5 | Q<<30 | 0x3D0000 (SHR)" },
	{ "sqrshrun s14, d25, #3", 0x7F3D8F2EU, "SQRSHRUN: 0x2F008C00 | 0x50000000 (scalar) | 14 | 25<<5 | 0x3D0000 (SHR)" },
	{ "sqshrn v15.8b, v26.8h, #3", 0x0F0D974FU, "SQSHRN: 0x0F009400 | 15 | 26<<5 | 0xD0000 (SHR)" },
	{ "sqshrn v16.2s, v27.2d, #3", 0x0F3D9770U, "SQSHRN: 0x0F009400 | 16 | 27<<5 | 0x3D0000 (SHR)" },
	{ "sqshrn2 v17.4s, v28.2d, #3", 0x4F3D9791U, "SQSHRN2: 0x0F009400 | 17 | 28<<5 | Q<<30 | 0x3D0000 (SHR)" },
	{ "sqshrn s18, d29, #3", 0x5F3D97B2U, "SQSHRN: 0x0F009400 | 0x50000000 (scalar) | 18 | 29<<5 | 0x3D0000 (SHR)" },
	{ "uqshrn v19.8b, v30.8h, #3", 0x2F0D97D3U, "UQSHRN: 0x2F009400 | 19 | 30<<5 | 0xD0000 (SHR)" },
	{ "uqshrn v20.2s, v31.2d, #3", 0x2F3D97F4U, "UQSHRN: 0x2F009400 | 20 | 31<<5 | 0x3D0000 (SHR)" },
	{ "uqshrn2 v21.4s, v0.2d, #3", 0x6F3D9415U, "UQSHRN2: 0x2F009400 | 21 | 0<<5 | Q<<30 | 0x3D0000 (SHR)" },
	{ "uqshrn s22, d1, #3", 0x7F3D9436U, "UQSHRN: 0x2F009400 | 0x50000000 (scalar) | 22 | 1<<5 | 0x3D0000 (SHR)" },
	{ "sqrshrn v23.8b, v2.8h, #3", 0x0F0D9C57U, "SQRSHRN: 0x0F009C00 | 23 | 2<<5 | 0xD0000 (SHR)" },
	{ "sqrshrn v24.2s, v3.2d, #3", 0x0F3D9C78U, "SQRSHRN: 0x0F009C00 | 24 | 3<<5 | 0x3D0000 (SHR)" },
	{ "sqrshrn2 v25.4s, v4.2d, #3", 0x4F3D9C99U, "SQRSHRN2: 0x0F009C00 | 25 | 4<<5 | Q<<30 | 0x3D0000 (SHR)" },
	{ "sqrshrn s26, d5, #3", 0x5F3D9CBAU, "SQRSHRN: 0x0F009C00 | 0x50000000 (scalar) | 26 | 5<<5 | 0x3D0000 (SHR)" },
	{ "uqrshrn v27.8b, v6.8h, #3", 0x2F0D9CDBU, "UQRSHRN: 0x2F009C00 | 27 | 6<<5 | 0xD0000 (SHR)" },
	{ "uqrshrn v28.2s, v7.2d, #3", 0x2F3D9CFCU, "UQRSHRN: 0x2F009C00 | 28 | 7<<5 | 0x3D0000 (SHR)" },
	{ "uqrshrn2 v29.4s, v8.2d, #3", 0x6F3D9D1DU, "UQRSHRN2: 0x2F009C00 | 29 | 8<<5 | Q<<30 | 0x3D0000 (SHR)" },
	{ "uqrshrn s30, d9, #3", 0x7F3D9D3EU, "UQRSHRN: 0x2F009C00 | 0x50000000 (scalar) | 30 | 9<<5 | 0x3D0000 (SHR)" },
	{ "sshll v31.8h, v10.8b, #5", 0x0F0DA55FU, "SSHLL: 0x0F00A400 | 31 | 10<<5 | 0xD0000 (SHL)" },
	{ "sshll v0.2d, v11.2s, #5", 0x0F25A560U, "SSHLL: 0x0F00A400 | 0 | 11<<5 | 0x250000 (SHL)" },
	{ "sshll2 v1.2d, v12.4s, #5", 0x4F25A581U, "SSHLL2: 0x0F00A400 | 1 | 12<<5 | Q<<30 | 0x250000 (SHL)" },
	{ "ushll v2.8h, v13.8b, #5", 0x2F0DA5A2U, "USHLL: 0x2F00A400 | 2 | 13<<5 | 0xD0000 (SHL)" },
	{ "ushll v3.2d, v14.2s, #5", 0x2F25A5C3U, "USHLL: 0x2F00A400 | 3 | 14<<5 | 0x250000 (SHL)" },
	{ "ushll2 v4.2d, v15.4s, #5", 0x6F25A5E4U, "USHLL2: 0x2F00A400 | 4 | 15<<5 | Q<<30 | 0x250000 (SHL)" },
	{ "sxtl v5.8h, v16.8b", 0x0F08A605U, "SXTL: 0x0F00A400 | 5 | 16<<5 | 0x80000 (size)" },
	{ "sxtl v6.2d, v17.2s", 0x0F20A626U, "SXTL: 0x0F00A400 | 6 | 17<<5 | 0x200000 (size)" },
	{ "sxtl2 v7.2d, v18.4s", 0x4F20A647U, "SXTL2: 0x0F00A400 | 7 | 18<<5 | Q<<30 | 0x200000 (size)" },
	{ "uxtl v8.8h, v19.8b", 0x2F08A668U, "UXTL: 0x2F00A400 | 8 | 19<<5 | 0x80000 (size)" },
	{ "uxtl v9.2d, v20.2s", 0x2F20A689U, "UXTL: 0x2F00A400 | 9 | 20<<5 | 0x200000 (size)" },
	{ "uxtl2 v10.2d, v21.4s", 0x6F20A6AAU, "UXTL2: 0x2F00A400 | 10 | 21<<5 | Q<<30 | 0x200000 (size)" }
};

/*
 * The instructions on lanes, the permutations, ext and the table lookups.  imm5 (bits 20:16) is the index above the lowest
 * set bit, which gives the size; the table starts in bits 9:5 and has its number less 1 in bits 14:13.  The last two
 * write a list as a range.
 */
static const struct a64_vector vec_lane_vectors[] = {
	{ "dup v11.8b, v22.b[15]", 0x0E1F06CBU, "DUP: 0x0E000400 | 11 | 0x1F02C0 (RN_LANE)" },
	{ "dup v12.2d, v23.d[1]", 0x4E1806ECU, "DUP: 0x0E000400 | 12 | Q<<30 | 0x1802E0 (RN_LANE)" },
	{ "dup d13, v24.d[1]", 0x5E18070DU, "DUP: 0x0E000400 | 0x50000000 (scalar) | 13 | 0x180300 (RN_LANE)" },
	{ "mov d14, v25.d[1]", 0x5E18072EU, "MOV: 0x0E000400 | 0x50000000 (scalar) | 14 | 0x180320 (RN_LANE)" },
	{ "dup v15.8b, w26", 0x0E010F4FU, "DUP: 0x0E000C00 | 15 | 26<<5 | 0x10000 (size)" },
	{ "dup v16.2d, x27", 0x4E080F70U, "DUP: 0x0E000C00 | 16 | 27<<5 | Q<<30 | 0x80000 (size)" },
	{ "smov w17, v28.b[15]", 0x0E1F2F91U, "SMOV: 0x0E002C00 | 17 | 0x1F0380 (RN_LANE)" },
	{ "smov w18, v29.h[7]", 0x0E1E2FB2U, "SMOV: 0x0E002C00 | 18 | 0x1E03A0 (RN_LANE)" },
	{ "smov x19, v30.b[15]", 0x4E1F2FD3U, "SMOV: 0x4E002C00 | 19 | 0x1F03C0 (RN_LANE)" },
	{ "smov x20, v31.s[3]", 0x4E1C2FF4U, "SMOV: 0x4E002C00 | 20 | 0x1C03E0 (RN_LANE)" },
	{ "umov w21, v0.b[15]", 0x0E1F3C15U, "UMOV: 0x0E003C00 | 21 | 0x1F0000 (RN_LANE)" },
	{ "umov w22, v1.s[3]", 0x0E1C3C36U, "UMOV: 0x0E003C00 | 22 | 0x1C0020 (RN_LANE)" },
	{ "umov x23, v2.d[1]", 0x4E183C57U, "UMOV: 0x4E003C00 | 23 | 0x180040 (RN_LANE)" },
	{ "mov w24, v3.s[3]", 0x0E1C3C78U, "MOV: 0x0E003C00 | 24 | 0x1C0060 (RN_LANE)" },
	{ "mov x25, v4.d[1]", 0x4E183C99U, "MOV: 0x4E003C00 | 25 | 0x180080 (RN_LANE)" },
	{ "ins v26.b[15], w5", 0x4E1F1CBAU, "INS: 0x4E001C00 | 5<<5 | 0x1F001A (RD_LANE)" },
	{ "ins v27.d[1], x6", 0x4E181CDBU, "INS: 0x4E001C00 | 6<<5 | 0x18001B (RD_LANE)" },
	{ "mov v28.b[15], w7", 0x4E1F1CFCU, "MOV: 0x4E001C00 | 7<<5 | 0x1F001C (RD_LANE)" },
	{ "mov v29.d[1], x8", 0x4E181D1DU, "MOV: 0x4E001C00 | 8<<5 | 0x18001D (RD_LANE)" },
	{ "ins v30.b[15], v9.b[15]", 0x6E1F7D3EU, "INS: 0x6E000400 | 0x1F793E (RD_LANE, RN_LANE4)" },
	{ "ins v31.d[1], v10.d[1]", 0x6E18455FU, "INS: 0x6E000400 | 0x18415F (RD_LANE, RN_LANE4)" },
	{ "mov v0.b[15], v11.b[15]", 0x6E1F7D60U, "MOV: 0x6E000400 | 0x1F7960 (RD_LANE, RN_LANE4)" },
	{ "mov v1.d[1], v12.d[1]", 0x6E184581U, "MOV: 0x6E000400 | 0x184181 (RD_LANE, RN_LANE4)" },
	{ "fmov x2, v13.d[1]", 0x9EAE01A2U, "FMOV: 0x9EAE0000 | 2 | 0x1A0 (RN_TOP)" },
	{ "fmov v3.d[1], x14", 0x9EAF01C3U, "FMOV: 0x9EAF0000 | 14<<5 | 0x3 (RD_TOP)" },
	{ "uzp1 v4.8b, v15.8b, v2.8b", 0x0E0219E4U, "UZP1: 0x0E001800 | 4 | 15<<5 | 2<<16" },
	{ "uzp1 v5.2d, v16.2d, v3.2d", 0x4EC31A05U, "UZP1: 0x0E001800 | 5 | 16<<5 | 3<<16 | Q<<30 | 3<<22 (size)" },
	{ "trn1 v6.8b, v17.8b, v4.8b", 0x0E042A26U, "TRN1: 0x0E002800 | 6 | 17<<5 | 4<<16" },
	{ "trn1 v7.2d, v18.2d, v5.2d", 0x4EC52A47U, "TRN1: 0x0E002800 | 7 | 18<<5 | 5<<16 | Q<<30 | 3<<22 (size)" },
	{ "zip1 v8.8b, v19.8b, v6.8b", 0x0E063A68U, "ZIP1: 0x0E003800 | 8 | 19<<5 | 6<<16" },
	{ "zip1 v9.2d, v20.2d, v7.2d", 0x4EC73A89U, "ZIP1: 0x0E003800 | 9 | 20<<5 | 7<<16 | Q<<30 | 3<<22 (size)" },
	{ "uzp2 v10.8b, v21.8b, v8.8b", 0x0E085AAAU, "UZP2: 0x0E005800 | 10 | 21<<5 | 8<<16" },
	{ "uzp2 v11.2d, v22.2d, v9.2d", 0x4EC95ACBU, "UZP2: 0x0E005800 | 11 | 22<<5 | 9<<16 | Q<<30 | 3<<22 (size)" },
	{ "trn2 v12.8b, v23.8b, v10.8b", 0x0E0A6AECU, "TRN2: 0x0E006800 | 12 | 23<<5 | 10<<16" },
	{ "trn2 v13.2d, v24.2d, v11.2d", 0x4ECB6B0DU, "TRN2: 0x0E006800 | 13 | 24<<5 | 11<<16 | Q<<30 | 3<<22 (size)" },
	{ "zip2 v14.8b, v25.8b, v12.8b", 0x0E0C7B2EU, "ZIP2: 0x0E007800 | 14 | 25<<5 | 12<<16" },
	{ "zip2 v15.2d, v26.2d, v13.2d", 0x4ECD7B4FU, "ZIP2: 0x0E007800 | 15 | 26<<5 | 13<<16 | Q<<30 | 3<<22 (size)" },
	{ "ext v16.8b, v27.8b, v14.8b, #3", 0x2E0E1B70U, "EXT: 0x2E000000 | 16 | 27<<5 | 14<<16 | 0x1800 (EXT)" },
	{ "ext v17.16b, v28.16b, v15.16b, #11", 0x6E0F5B91U, "EXT: 0x2E000000 | 17 | 28<<5 | 15<<16 | Q<<30 | 0x5800 (EXT)" },
	{ "tbl v18.8b, { v29.16b, v30.16b, v31.16b }, v0.8b", 0x0E0043B2U, "TBL: 0x0E000000 | 18 | 0<<16 | 0x43A0 (TBL)" },
	{ "tbl v19.16b, { v30.16b, v31.16b, v0.16b }, v1.16b", 0x4E0143D3U, "TBL: 0x0E000000 | 19 | 1<<16 | Q<<30 | 0x43C0 (TBL)" },
	{ "tbx v20.8b, { v31.16b, v0.16b, v1.16b }, v2.8b", 0x0E0253F4U, "TBX: 0x0E001000 | 20 | 2<<16 | 0x43E0 (TBL)" },
	{ "tbx v21.16b, { v0.16b, v1.16b, v2.16b }, v3.16b", 0x4E035015U, "TBX: 0x0E001000 | 21 | 3<<16 | Q<<30 | 0x4000 (TBL)" },
	{ "tbl v18.8b, { v29.16b-v31.16b }, v0.8b", 0x0E0043B2U, "TBL: 0x0E000000 | 18 | 0<<16 | 0x43A0 (TBL), a range" },
	{ "tbx v20.8b, { v31.16b-v1.16b }, v2.8b", 0x0E0253F4U, "TBX: 0x0E001000 | 20 | 2<<16 | 0x43E0 (TBL), a range over v31" }
};

/*
 * The instructions with a modified immediate.  imm8 is a:b:c in bits 18:16 and d:e:f:g:h in bits 9:5; cmode and op are in
 * the base.  The last seven leave the shift out, which is a shift of 0, or write the value another way.
 */
static const struct a64_vector vec_imm_vectors[] = {
	{ "movi v22.8b, #165", 0x0F05E4B6U, "MOVI: 0x0F00E400 | 22 | 0x500A0 (IMM8)" },
	{ "movi v23.16b, #165", 0x4F05E4B7U, "MOVI: 0x0F00E400 | 23 | Q<<30 | 0x500A0 (IMM8)" },
	{ "movi v24.4h, #165, lsl #8", 0x0F05A4B8U, "MOVI: 0x0F008400 | 24 | 0x520A0 (IMM8, LSL16)" },
	{ "movi v25.8h, #165, lsl #8", 0x4F05A4B9U, "MOVI: 0x0F008400 | 25 | Q<<30 | 0x520A0 (IMM8, LSL16)" },
	{ "movi v26.2s, #165, lsl #8", 0x0F0524BAU, "MOVI: 0x0F000400 | 26 | 0x520A0 (IMM8, LSL32)" },
	{ "movi v27.4s, #165, lsl #8", 0x4F0524BBU, "MOVI: 0x0F000400 | 27 | Q<<30 | 0x520A0 (IMM8, LSL32)" },
	{ "movi v28.2s, #165, msl #16", 0x0F05D4BCU, "MOVI: 0x0F00C400 | 28 | 0x510A0 (IMM8, MSL)" },
	{ "movi v29.4s, #165, msl #16", 0x4F05D4BDU, "MOVI: 0x0F00C400 | 29 | Q<<30 | 0x510A0 (IMM8, MSL)" },
	{ "movi v30.2d, #0xff0000ffff00ff", 0x6F02E5BEU, "MOVI: 0x2F00E400 | 30 | Q<<30 | 0x201A0 (IMM64)" },
	{ "movi d31, #0xff0000ffff00ff", 0x2F02E5BFU, "MOVI: 0x2F00E400 | 31 | 0x201A0 (IMM64)" },
	{ "mvni v0.4h, #165, lsl #8", 0x2F05A4A0U, "MVNI: 0x2F008400 | 0 | 0x520A0 (IMM8, LSL16)" },
	{ "mvni v1.8h, #165, lsl #8", 0x6F05A4A1U, "MVNI: 0x2F008400 | 1 | Q<<30 | 0x520A0 (IMM8, LSL16)" },
	{ "mvni v2.2s, #165, lsl #8", 0x2F0524A2U, "MVNI: 0x2F000400 | 2 | 0x520A0 (IMM8, LSL32)" },
	{ "mvni v3.4s, #165, lsl #8", 0x6F0524A3U, "MVNI: 0x2F000400 | 3 | Q<<30 | 0x520A0 (IMM8, LSL32)" },
	{ "mvni v4.2s, #165, msl #16", 0x2F05D4A4U, "MVNI: 0x2F00C400 | 4 | 0x510A0 (IMM8, MSL)" },
	{ "mvni v5.4s, #165, msl #16", 0x6F05D4A5U, "MVNI: 0x2F00C400 | 5 | Q<<30 | 0x510A0 (IMM8, MSL)" },
	{ "orr v6.4h, #165, lsl #8", 0x0F05B4A6U, "ORR: 0x0F009400 | 6 | 0x520A0 (IMM8, LSL16)" },
	{ "orr v7.8h, #165, lsl #8", 0x4F05B4A7U, "ORR: 0x0F009400 | 7 | Q<<30 | 0x520A0 (IMM8, LSL16)" },
	{ "orr v8.2s, #165, lsl #8", 0x0F0534A8U, "ORR: 0x0F001400 | 8 | 0x520A0 (IMM8, LSL32)" },
	{ "orr v9.4s, #165, lsl #8", 0x4F0534A9U, "ORR: 0x0F001400 | 9 | Q<<30 | 0x520A0 (IMM8, LSL32)" },
	{ "bic v10.4h, #165, lsl #8", 0x2F05B4AAU, "BIC: 0x2F009400 | 10 | 0x520A0 (IMM8, LSL16)" },
	{ "bic v11.8h, #165, lsl #8", 0x6F05B4ABU, "BIC: 0x2F009400 | 11 | Q<<30 | 0x520A0 (IMM8, LSL16)" },
	{ "bic v12.2s, #165, lsl #8", 0x2F0534ACU, "BIC: 0x2F001400 | 12 | 0x520A0 (IMM8, LSL32)" },
	{ "bic v13.4s, #165, lsl #8", 0x6F0534ADU, "BIC: 0x2F001400 | 13 | Q<<30 | 0x520A0 (IMM8, LSL32)" },
	{ "fmov v14.2s, #-1.75", 0x0F07F78EU, "FMOV: 0x0F00F400 | 14 | 0x70380 (FIMM8)" },
	{ "fmov v15.4s, #-1.75", 0x4F07F78FU, "FMOV: 0x0F00F400 | 15 | Q<<30 | 0x70380 (FIMM8)" },
	{ "fmov v16.2d, #-1.75", 0x6F07F790U, "FMOV: 0x6F00F400 | 16 | 0x70380 (FIMM8)" },
	{ "movi v0.4s, #1", 0x4F000420U, "MOVI: 0x0F000400 | Q<<30 | 1<<5 (IMM8), no shift" },
	{ "movi v1.4h, #255", 0x0F0787E1U, "MOVI: 0x0F008400 | 1 | 7<<16 | 31<<5 (IMM8), no shift" },
	{ "orr v2.2s, #1", 0x0F001422U, "ORR: 0x0F001400 | 2 | 1<<5 (IMM8), no shift" },
	{ "fmov v3.2s, #1", 0x0F03F603U, "FMOV: 0x0F00F400 | 3 | imm8 0x70 (3<<16 | 16<<5), an integer" },
	{ "movi v4.2d, #-1", 0x6F07E7E4U, "MOVI: 0x2F00E400 | 4 | Q<<30 | 7<<16 | 31<<5 (IMM64)" },
	{ "movi d5, #0xffffffffffffffff", 0x2F07E7E5U, "MOVI: 0x2F00E400 | 5 | 7<<16 | 31<<5 (IMM64)" },
	{ "bic v6.8h, #0", 0x6F009406U, "BIC: 0x2F009400 | 6 | Q<<30, no shift" }
};

/*
 * The loads and stores of structures.  Rn is the base, bit 23 the post-index with Rm in bits 20:16 (31 for the number of
 * bytes transferred).  The lane of a single structure is in Q, S and size.  The last ones write a list as a range,
 * name x30 as lr, and post-index by one element of each size.
 */
static const struct a64_vector vec_mem_vectors[] = {
	{ "ld1 { v17.8b }, [x9]", 0x0C407131U, "LD1: 0x0C407000 | 17 | 9<<5" },
	{ "ld1 { v17.8b }, [x9], #8", 0x0CDF7131U, "LD1: 0x0C407131 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld1 { v17.8b }, [x9], x11", 0x0CCB7131U, "LD1: 0x0C407131 | 1<<23 | 11<<16, post-index by x11" },
	{ "ld1 { v18.2d }, [x9]", 0x4C407D32U, "LD1: 0x0C407000 | 18 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "ld1 { v19.8b, v20.8b }, [x9]", 0x0C40A133U, "LD1: 0x0C40A000 | 19 | 9<<5" },
	{ "ld1 { v19.8b, v20.8b }, [x9], #16", 0x0CDFA133U, "LD1: 0x0C40A133 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld1 { v19.8b, v20.8b }, [x9], x11", 0x0CCBA133U, "LD1: 0x0C40A133 | 1<<23 | 11<<16, post-index by x11" },
	{ "ld1 { v20.2d, v21.2d }, [x9]", 0x4C40AD34U, "LD1: 0x0C40A000 | 20 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "ld1 { v21.8b, v22.8b, v23.8b }, [x9]", 0x0C406135U, "LD1: 0x0C406000 | 21 | 9<<5" },
	{ "ld1 { v21.8b, v22.8b, v23.8b }, [x9], #24", 0x0CDF6135U, "LD1: 0x0C406135 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld1 { v21.8b, v22.8b, v23.8b }, [x9], x11", 0x0CCB6135U, "LD1: 0x0C406135 | 1<<23 | 11<<16, post-index by x11" },
	{ "ld1 { v22.2d, v23.2d, v24.2d }, [x9]", 0x4C406D36U, "LD1: 0x0C406000 | 22 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "ld1 { v23.8b, v24.8b, v25.8b, v26.8b }, [x9]", 0x0C402137U, "LD1: 0x0C402000 | 23 | 9<<5" },
	{ "ld1 { v23.8b, v24.8b, v25.8b, v26.8b }, [x9], #32", 0x0CDF2137U, "LD1: 0x0C402137 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld1 { v23.8b, v24.8b, v25.8b, v26.8b }, [x9], x11", 0x0CCB2137U, "LD1: 0x0C402137 | 1<<23 | 11<<16, post-index by x11" },
	{ "ld1 { v24.2d, v25.2d, v26.2d, v27.2d }, [x9]", 0x4C402D38U, "LD1: 0x0C402000 | 24 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "ld2 { v25.8b, v26.8b }, [x9]", 0x0C408139U, "LD2: 0x0C408000 | 25 | 9<<5" },
	{ "ld2 { v25.8b, v26.8b }, [x9], #16", 0x0CDF8139U, "LD2: 0x0C408139 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld2 { v25.8b, v26.8b }, [x9], x11", 0x0CCB8139U, "LD2: 0x0C408139 | 1<<23 | 11<<16, post-index by x11" },
	{ "ld2 { v26.2d, v27.2d }, [x9]", 0x4C408D3AU, "LD2: 0x0C408000 | 26 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "ld3 { v27.8b, v28.8b, v29.8b }, [x9]", 0x0C40413BU, "LD3: 0x0C404000 | 27 | 9<<5" },
	{ "ld3 { v27.8b, v28.8b, v29.8b }, [x9], #24", 0x0CDF413BU, "LD3: 0x0C40413B | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld3 { v27.8b, v28.8b, v29.8b }, [x9], x11", 0x0CCB413BU, "LD3: 0x0C40413B | 1<<23 | 11<<16, post-index by x11" },
	{ "ld3 { v28.2d, v29.2d, v30.2d }, [x9]", 0x4C404D3CU, "LD3: 0x0C404000 | 28 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "ld4 { v29.8b, v30.8b, v31.8b, v0.8b }, [x9]", 0x0C40013DU, "LD4: 0x0C400000 | 29 | 9<<5" },
	{ "ld4 { v29.8b, v30.8b, v31.8b, v0.8b }, [x9], #32", 0x0CDF013DU, "LD4: 0x0C40013D | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld4 { v29.8b, v30.8b, v31.8b, v0.8b }, [x9], x11", 0x0CCB013DU, "LD4: 0x0C40013D | 1<<23 | 11<<16, post-index by x11" },
	{ "ld4 { v30.2d, v31.2d, v0.2d, v1.2d }, [x9]", 0x4C400D3EU, "LD4: 0x0C400000 | 30 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "st1 { v31.8b }, [x9]", 0x0C00713FU, "ST1: 0x0C007000 | 31 | 9<<5" },
	{ "st1 { v31.8b }, [x9], #8", 0x0C9F713FU, "ST1: 0x0C00713F | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "st1 { v31.8b }, [x9], x11", 0x0C8B713FU, "ST1: 0x0C00713F | 1<<23 | 11<<16, post-index by x11" },
	{ "st1 { v0.2d }, [x9]", 0x4C007D20U, "ST1: 0x0C007000 | 0 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "st1 { v1.8b, v2.8b }, [x9]", 0x0C00A121U, "ST1: 0x0C00A000 | 1 | 9<<5" },
	{ "st1 { v1.8b, v2.8b }, [x9], #16", 0x0C9FA121U, "ST1: 0x0C00A121 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "st1 { v1.8b, v2.8b }, [x9], x11", 0x0C8BA121U, "ST1: 0x0C00A121 | 1<<23 | 11<<16, post-index by x11" },
	{ "st1 { v2.2d, v3.2d }, [x9]", 0x4C00AD22U, "ST1: 0x0C00A000 | 2 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "st1 { v3.8b, v4.8b, v5.8b }, [x9]", 0x0C006123U, "ST1: 0x0C006000 | 3 | 9<<5" },
	{ "st1 { v3.8b, v4.8b, v5.8b }, [x9], #24", 0x0C9F6123U, "ST1: 0x0C006123 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "st1 { v3.8b, v4.8b, v5.8b }, [x9], x11", 0x0C8B6123U, "ST1: 0x0C006123 | 1<<23 | 11<<16, post-index by x11" },
	{ "st1 { v4.2d, v5.2d, v6.2d }, [x9]", 0x4C006D24U, "ST1: 0x0C006000 | 4 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "st1 { v5.8b, v6.8b, v7.8b, v8.8b }, [x9]", 0x0C002125U, "ST1: 0x0C002000 | 5 | 9<<5" },
	{ "st1 { v5.8b, v6.8b, v7.8b, v8.8b }, [x9], #32", 0x0C9F2125U, "ST1: 0x0C002125 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "st1 { v5.8b, v6.8b, v7.8b, v8.8b }, [x9], x11", 0x0C8B2125U, "ST1: 0x0C002125 | 1<<23 | 11<<16, post-index by x11" },
	{ "st1 { v6.2d, v7.2d, v8.2d, v9.2d }, [x9]", 0x4C002D26U, "ST1: 0x0C002000 | 6 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "st2 { v7.8b, v8.8b }, [x9]", 0x0C008127U, "ST2: 0x0C008000 | 7 | 9<<5" },
	{ "st2 { v7.8b, v8.8b }, [x9], #16", 0x0C9F8127U, "ST2: 0x0C008127 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "st2 { v7.8b, v8.8b }, [x9], x11", 0x0C8B8127U, "ST2: 0x0C008127 | 1<<23 | 11<<16, post-index by x11" },
	{ "st2 { v8.2d, v9.2d }, [x9]", 0x4C008D28U, "ST2: 0x0C008000 | 8 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "st3 { v9.8b, v10.8b, v11.8b }, [x9]", 0x0C004129U, "ST3: 0x0C004000 | 9 | 9<<5" },
	{ "st3 { v9.8b, v10.8b, v11.8b }, [x9], #24", 0x0C9F4129U, "ST3: 0x0C004129 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "st3 { v9.8b, v10.8b, v11.8b }, [x9], x11", 0x0C8B4129U, "ST3: 0x0C004129 | 1<<23 | 11<<16, post-index by x11" },
	{ "st3 { v10.2d, v11.2d, v12.2d }, [x9]", 0x4C004D2AU, "ST3: 0x0C004000 | 10 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "st4 { v11.8b, v12.8b, v13.8b, v14.8b }, [x9]", 0x0C00012BU, "ST4: 0x0C000000 | 11 | 9<<5" },
	{ "st4 { v11.8b, v12.8b, v13.8b, v14.8b }, [x9], #32", 0x0C9F012BU, "ST4: 0x0C00012B | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "st4 { v11.8b, v12.8b, v13.8b, v14.8b }, [x9], x11", 0x0C8B012BU, "ST4: 0x0C00012B | 1<<23 | 11<<16, post-index by x11" },
	{ "st4 { v12.2d, v13.2d, v14.2d, v15.2d }, [x9]", 0x4C000D2CU, "ST4: 0x0C000000 | 12 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "ld1 { v13.b }[15], [x9]", 0x4D401D2DU, "LD1: 0x0D400000 | 9<<5 | Q<<30 | 0x1C0D (RD_LDLANE)" },
	{ "ld1 { v13.b }[15], [x9], #1", 0x4DDF1D2DU, "LD1: 0x4D401D2D | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld1 { v13.b }[15], [x9], x11", 0x4DCB1D2DU, "LD1: 0x4D401D2D | 1<<23 | 11<<16, post-index by x11" },
	{ "ld1 { v14.d }[1], [x9]", 0x4D40852EU, "LD1: 0x0D400000 | 9<<5 | Q<<30 | 0x840E (RD_LDLANE)" },
	{ "ld2 { v15.b, v16.b }[15], [x9]", 0x4D601D2FU, "LD2: 0x0D600000 | 9<<5 | Q<<30 | 0x1C0F (RD_LDLANE)" },
	{ "ld2 { v15.b, v16.b }[15], [x9], #2", 0x4DFF1D2FU, "LD2: 0x4D601D2F | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld2 { v15.b, v16.b }[15], [x9], x11", 0x4DEB1D2FU, "LD2: 0x4D601D2F | 1<<23 | 11<<16, post-index by x11" },
	{ "ld2 { v16.d, v17.d }[1], [x9]", 0x4D608530U, "LD2: 0x0D600000 | 9<<5 | Q<<30 | 0x8410 (RD_LDLANE)" },
	{ "ld3 { v17.b, v18.b, v19.b }[15], [x9]", 0x4D403D31U, "LD3: 0x0D402000 | 9<<5 | Q<<30 | 0x1C11 (RD_LDLANE)" },
	{ "ld3 { v17.b, v18.b, v19.b }[15], [x9], #3", 0x4DDF3D31U, "LD3: 0x4D403D31 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld3 { v17.b, v18.b, v19.b }[15], [x9], x11", 0x4DCB3D31U, "LD3: 0x4D403D31 | 1<<23 | 11<<16, post-index by x11" },
	{ "ld3 { v18.d, v19.d, v20.d }[1], [x9]", 0x4D40A532U, "LD3: 0x0D402000 | 9<<5 | Q<<30 | 0x8412 (RD_LDLANE)" },
	{ "ld4 { v19.b, v20.b, v21.b, v22.b }[15], [x9]", 0x4D603D33U, "LD4: 0x0D602000 | 9<<5 | Q<<30 | 0x1C13 (RD_LDLANE)" },
	{ "ld4 { v19.b, v20.b, v21.b, v22.b }[15], [x9], #4", 0x4DFF3D33U, "LD4: 0x4D603D33 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld4 { v19.b, v20.b, v21.b, v22.b }[15], [x9], x11", 0x4DEB3D33U, "LD4: 0x4D603D33 | 1<<23 | 11<<16, post-index by x11" },
	{ "ld4 { v20.d, v21.d, v22.d, v23.d }[1], [x9]", 0x4D60A534U, "LD4: 0x0D602000 | 9<<5 | Q<<30 | 0x8414 (RD_LDLANE)" },
	{ "st1 { v21.b }[15], [x9]", 0x4D001D35U, "ST1: 0x0D000000 | 9<<5 | Q<<30 | 0x1C15 (RD_LDLANE)" },
	{ "st1 { v21.b }[15], [x9], #1", 0x4D9F1D35U, "ST1: 0x4D001D35 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "st1 { v21.b }[15], [x9], x11", 0x4D8B1D35U, "ST1: 0x4D001D35 | 1<<23 | 11<<16, post-index by x11" },
	{ "st1 { v22.d }[1], [x9]", 0x4D008536U, "ST1: 0x0D000000 | 9<<5 | Q<<30 | 0x8416 (RD_LDLANE)" },
	{ "st2 { v23.b, v24.b }[15], [x9]", 0x4D201D37U, "ST2: 0x0D200000 | 9<<5 | Q<<30 | 0x1C17 (RD_LDLANE)" },
	{ "st2 { v23.b, v24.b }[15], [x9], #2", 0x4DBF1D37U, "ST2: 0x4D201D37 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "st2 { v23.b, v24.b }[15], [x9], x11", 0x4DAB1D37U, "ST2: 0x4D201D37 | 1<<23 | 11<<16, post-index by x11" },
	{ "st2 { v24.d, v25.d }[1], [x9]", 0x4D208538U, "ST2: 0x0D200000 | 9<<5 | Q<<30 | 0x8418 (RD_LDLANE)" },
	{ "st3 { v25.b, v26.b, v27.b }[15], [x9]", 0x4D003D39U, "ST3: 0x0D002000 | 9<<5 | Q<<30 | 0x1C19 (RD_LDLANE)" },
	{ "st3 { v25.b, v26.b, v27.b }[15], [x9], #3", 0x4D9F3D39U, "ST3: 0x4D003D39 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "st3 { v25.b, v26.b, v27.b }[15], [x9], x11", 0x4D8B3D39U, "ST3: 0x4D003D39 | 1<<23 | 11<<16, post-index by x11" },
	{ "st3 { v26.d, v27.d, v28.d }[1], [x9]", 0x4D00A53AU, "ST3: 0x0D002000 | 9<<5 | Q<<30 | 0x841A (RD_LDLANE)" },
	{ "st4 { v27.b, v28.b, v29.b, v30.b }[15], [x9]", 0x4D203D3BU, "ST4: 0x0D202000 | 9<<5 | Q<<30 | 0x1C1B (RD_LDLANE)" },
	{ "st4 { v27.b, v28.b, v29.b, v30.b }[15], [x9], #4", 0x4DBF3D3BU, "ST4: 0x4D203D3B | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "st4 { v27.b, v28.b, v29.b, v30.b }[15], [x9], x11", 0x4DAB3D3BU, "ST4: 0x4D203D3B | 1<<23 | 11<<16, post-index by x11" },
	{ "st4 { v28.d, v29.d, v30.d, v31.d }[1], [x9]", 0x4D20A53CU, "ST4: 0x0D202000 | 9<<5 | Q<<30 | 0x841C (RD_LDLANE)" },
	{ "ld1r { v29.8b }, [x9]", 0x0D40C13DU, "LD1R: 0x0D40C000 | 29 | 9<<5" },
	{ "ld1r { v29.8b }, [x9], #1", 0x0DDFC13DU, "LD1R: 0x0D40C13D | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld1r { v29.8b }, [x9], x11", 0x0DCBC13DU, "LD1R: 0x0D40C13D | 1<<23 | 11<<16, post-index by x11" },
	{ "ld1r { v30.2d }, [x9]", 0x4D40CD3EU, "LD1R: 0x0D40C000 | 30 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "ld2r { v31.8b, v0.8b }, [x9]", 0x0D60C13FU, "LD2R: 0x0D60C000 | 31 | 9<<5" },
	{ "ld2r { v31.8b, v0.8b }, [x9], #2", 0x0DFFC13FU, "LD2R: 0x0D60C13F | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld2r { v31.8b, v0.8b }, [x9], x11", 0x0DEBC13FU, "LD2R: 0x0D60C13F | 1<<23 | 11<<16, post-index by x11" },
	{ "ld2r { v0.2d, v1.2d }, [x9]", 0x4D60CD20U, "LD2R: 0x0D60C000 | 0 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "ld3r { v1.8b, v2.8b, v3.8b }, [x9]", 0x0D40E121U, "LD3R: 0x0D40E000 | 1 | 9<<5" },
	{ "ld3r { v1.8b, v2.8b, v3.8b }, [x9], #3", 0x0DDFE121U, "LD3R: 0x0D40E121 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld3r { v1.8b, v2.8b, v3.8b }, [x9], x11", 0x0DCBE121U, "LD3R: 0x0D40E121 | 1<<23 | 11<<16, post-index by x11" },
	{ "ld3r { v2.2d, v3.2d, v4.2d }, [x9]", 0x4D40ED22U, "LD3R: 0x0D40E000 | 2 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "ld4r { v3.8b, v4.8b, v5.8b, v6.8b }, [x9]", 0x0D60E123U, "LD4R: 0x0D60E000 | 3 | 9<<5" },
	{ "ld4r { v3.8b, v4.8b, v5.8b, v6.8b }, [x9], #4", 0x0DFFE123U, "LD4R: 0x0D60E123 | 1<<23 | 31<<16, post-index by the size: Rm=31" },
	{ "ld4r { v3.8b, v4.8b, v5.8b, v6.8b }, [x9], x11", 0x0DEBE123U, "LD4R: 0x0D60E123 | 1<<23 | 11<<16, post-index by x11" },
	{ "ld4r { v4.2d, v5.2d, v6.2d, v7.2d }, [x9]", 0x4D60ED24U, "LD4R: 0x0D60E000 | 4 | 9<<5 | Q<<30 | 0xC00 (size)" },
	{ "ld4 { v29.8b-v0.8b }, [x9]", 0x0C40013DU, "LD4: 0x0C400000 | 29 | 9<<5, a range over v31" },
	{ "ld2 { v15.b-v16.b }[15], [x9]", 0x4D601D2FU, "LD2: 0x0D600000 | 9<<5 | Q<<30 | 0x1C0F (RD_LDLANE), a range" },
	{ "ld1 { v17.8b }, [x9], lr", 0x0CDE7131U, "LD1: 0x0C407131 | 1<<23 | 30<<16, post-index by x30" },
	{ "ld1 { v1.h }[7], [x9], #2", 0x4DDF5921U, "LD1: 0x0D400000 | 9<<5 | 1 | Q<<30 | 0x5800 (RD_LDLANE) | 1<<23 | 31<<16" },
	{ "ld2 { v2.s, v3.s }[3], [x9], #8", 0x4DFF9122U, "LD2: 0x0D600000 | 9<<5 | 2 | Q<<30 | 0x9000 (RD_LDLANE) | 1<<23 | 31<<16" },
	{ "st4 { v4.d, v5.d, v6.d, v7.d }[1], [x9], #32", 0x4DBFA524U, "ST4: 0x0D202000 | 9<<5 | 4 | Q<<30 | 0x8400 (RD_LDLANE) | 1<<23 | 31<<16" },
	{ "ld1r { v5.4s }, [x9], #4", 0x4DDFC925U, "LD1R: 0x0D40C000 | 9<<5 | 5 | Q<<30 | 2<<10 (size) | 1<<23 | 31<<16" },
	{ "ld3r { v6.2d, v7.2d, v8.2d }, [x9], #24", 0x4DDFED26U, "LD3R: 0x0D40E000 | 9<<5 | 6 | Q<<30 | 3<<10 (size) | 1<<23 | 31<<16" }
};

/*
 * The floating-point forms: three of a kind, two registers, the conversions between sizes, those with a fixed-point
 * shift and the reductions.  sz (bit 22) is 1 for double precision.
 */
static const struct a64_vector vec_fp_vectors[] = {
	{ "fmaxnm v5.2s, v16.2s, v3.2s", 0x0E23C605U, "FMAXNM: 0x0E20C400 | 5 | 16<<5 | 3<<16" },
	{ "fmaxnm v6.2d, v17.2d, v4.2d", 0x4E64C626U, "FMAXNM: 0x0E20C400 | 6 | 17<<5 | 4<<16 | Q<<30 | 1<<22 (size)" },
	{ "fmla v7.2s, v18.2s, v5.2s", 0x0E25CE47U, "FMLA: 0x0E20CC00 | 7 | 18<<5 | 5<<16" },
	{ "fmla v8.2d, v19.2d, v6.2d", 0x4E66CE68U, "FMLA: 0x0E20CC00 | 8 | 19<<5 | 6<<16 | Q<<30 | 1<<22 (size)" },
	{ "fadd v9.2s, v20.2s, v7.2s", 0x0E27D689U, "FADD: 0x0E20D400 | 9 | 20<<5 | 7<<16" },
	{ "fadd v10.2d, v21.2d, v8.2d", 0x4E68D6AAU, "FADD: 0x0E20D400 | 10 | 21<<5 | 8<<16 | Q<<30 | 1<<22 (size)" },
	{ "fmulx v11.2s, v22.2s, v9.2s", 0x0E29DECBU, "FMULX: 0x0E20DC00 | 11 | 22<<5 | 9<<16" },
	{ "fmulx v12.2d, v23.2d, v10.2d", 0x4E6ADEECU, "FMULX: 0x0E20DC00 | 12 | 23<<5 | 10<<16 | Q<<30 | 1<<22 (size)" },
	{ "fmulx d13, d24, d11", 0x5E6BDF0DU, "FMULX: 0x0E20DC00 | 0x50000000 (scalar) | 13 | 24<<5 | 11<<16 | 1<<22 (size)" },
	{ "fcmeq v14.2s, v25.2s, v12.2s", 0x0E2CE72EU, "FCMEQ: 0x0E20E400 | 14 | 25<<5 | 12<<16" },
	{ "fcmeq v15.2d, v26.2d, v13.2d", 0x4E6DE74FU, "FCMEQ: 0x0E20E400 | 15 | 26<<5 | 13<<16 | Q<<30 | 1<<22 (size)" },
	{ "fcmeq d16, d27, d14", 0x5E6EE770U, "FCMEQ: 0x0E20E400 | 0x50000000 (scalar) | 16 | 27<<5 | 14<<16 | 1<<22 (size)" },
	{ "fmax v17.2s, v28.2s, v15.2s", 0x0E2FF791U, "FMAX: 0x0E20F400 | 17 | 28<<5 | 15<<16" },
	{ "fmax v18.2d, v29.2d, v0.2d", 0x4E60F7B2U, "FMAX: 0x0E20F400 | 18 | 29<<5 | 0<<16 | Q<<30 | 1<<22 (size)" },
	{ "frecps v19.2s, v30.2s, v1.2s", 0x0E21FFD3U, "FRECPS: 0x0E20FC00 | 19 | 30<<5 | 1<<16" },
	{ "frecps v20.2d, v31.2d, v2.2d", 0x4E62FFF4U, "FRECPS: 0x0E20FC00 | 20 | 31<<5 | 2<<16 | Q<<30 | 1<<22 (size)" },
	{ "frecps d21, d0, d3", 0x5E63FC15U, "FRECPS: 0x0E20FC00 | 0x50000000 (scalar) | 21 | 0<<5 | 3<<16 | 1<<22 (size)" },
	{ "fminnm v22.2s, v1.2s, v4.2s", 0x0EA4C436U, "FMINNM: 0x0EA0C400 | 22 | 1<<5 | 4<<16" },
	{ "fminnm v23.2d, v2.2d, v5.2d", 0x4EE5C457U, "FMINNM: 0x0EA0C400 | 23 | 2<<5 | 5<<16 | Q<<30 | 1<<22 (size)" },
	{ "fmls v24.2s, v3.2s, v6.2s", 0x0EA6CC78U, "FMLS: 0x0EA0CC00 | 24 | 3<<5 | 6<<16" },
	{ "fmls v25.2d, v4.2d, v7.2d", 0x4EE7CC99U, "FMLS: 0x0EA0CC00 | 25 | 4<<5 | 7<<16 | Q<<30 | 1<<22 (size)" },
	{ "fsub v26.2s, v5.2s, v8.2s", 0x0EA8D4BAU, "FSUB: 0x0EA0D400 | 26 | 5<<5 | 8<<16" },
	{ "fsub v27.2d, v6.2d, v9.2d", 0x4EE9D4DBU, "FSUB: 0x0EA0D400 | 27 | 6<<5 | 9<<16 | Q<<30 | 1<<22 (size)" },
	{ "fmin v28.2s, v7.2s, v10.2s", 0x0EAAF4FCU, "FMIN: 0x0EA0F400 | 28 | 7<<5 | 10<<16" },
	{ "fmin v29.2d, v8.2d, v11.2d", 0x4EEBF51DU, "FMIN: 0x0EA0F400 | 29 | 8<<5 | 11<<16 | Q<<30 | 1<<22 (size)" },
	{ "frsqrts v30.2s, v9.2s, v12.2s", 0x0EACFD3EU, "FRSQRTS: 0x0EA0FC00 | 30 | 9<<5 | 12<<16" },
	{ "frsqrts v31.2d, v10.2d, v13.2d", 0x4EEDFD5FU, "FRSQRTS: 0x0EA0FC00 | 31 | 10<<5 | 13<<16 | Q<<30 | 1<<22 (size)" },
	{ "frsqrts d0, d11, d14", 0x5EEEFD60U, "FRSQRTS: 0x0EA0FC00 | 0x50000000 (scalar) | 0 | 11<<5 | 14<<16 | 1<<22 (size)" },
	{ "fmaxnmp v1.2s, v12.2s, v15.2s", 0x2E2FC581U, "FMAXNMP: 0x2E20C400 | 1 | 12<<5 | 15<<16" },
	{ "fmaxnmp v2.2d, v13.2d, v0.2d", 0x6E60C5A2U, "FMAXNMP: 0x2E20C400 | 2 | 13<<5 | 0<<16 | Q<<30 | 1<<22 (size)" },
	{ "faddp v3.2s, v14.2s, v1.2s", 0x2E21D5C3U, "FADDP: 0x2E20D400 | 3 | 14<<5 | 1<<16" },
	{ "faddp v4.2d, v15.2d, v2.2d", 0x6E62D5E4U, "FADDP: 0x2E20D400 | 4 | 15<<5 | 2<<16 | Q<<30 | 1<<22 (size)" },
	{ "fmul v5.2s, v16.2s, v3.2s", 0x2E23DE05U, "FMUL: 0x2E20DC00 | 5 | 16<<5 | 3<<16" },
	{ "fmul v6.2d, v17.2d, v4.2d", 0x6E64DE26U, "FMUL: 0x2E20DC00 | 6 | 17<<5 | 4<<16 | Q<<30 | 1<<22 (size)" },
	{ "fcmge v7.2s, v18.2s, v5.2s", 0x2E25E647U, "FCMGE: 0x2E20E400 | 7 | 18<<5 | 5<<16" },
	{ "fcmge v8.2d, v19.2d, v6.2d", 0x6E66E668U, "FCMGE: 0x2E20E400 | 8 | 19<<5 | 6<<16 | Q<<30 | 1<<22 (size)" },
	{ "fcmge d9, d20, d7", 0x7E67E689U, "FCMGE: 0x2E20E400 | 0x50000000 (scalar) | 9 | 20<<5 | 7<<16 | 1<<22 (size)" },
	{ "facge v10.2s, v21.2s, v8.2s", 0x2E28EEAAU, "FACGE: 0x2E20EC00 | 10 | 21<<5 | 8<<16" },
	{ "facge v11.2d, v22.2d, v9.2d", 0x6E69EECBU, "FACGE: 0x2E20EC00 | 11 | 22<<5 | 9<<16 | Q<<30 | 1<<22 (size)" },
	{ "facge d12, d23, d10", 0x7E6AEEECU, "FACGE: 0x2E20EC00 | 0x50000000 (scalar) | 12 | 23<<5 | 10<<16 | 1<<22 (size)" },
	{ "fmaxp v13.2s, v24.2s, v11.2s", 0x2E2BF70DU, "FMAXP: 0x2E20F400 | 13 | 24<<5 | 11<<16" },
	{ "fmaxp v14.2d, v25.2d, v12.2d", 0x6E6CF72EU, "FMAXP: 0x2E20F400 | 14 | 25<<5 | 12<<16 | Q<<30 | 1<<22 (size)" },
	{ "fdiv v15.2s, v26.2s, v13.2s", 0x2E2DFF4FU, "FDIV: 0x2E20FC00 | 15 | 26<<5 | 13<<16" },
	{ "fdiv v16.2d, v27.2d, v14.2d", 0x6E6EFF70U, "FDIV: 0x2E20FC00 | 16 | 27<<5 | 14<<16 | Q<<30 | 1<<22 (size)" },
	{ "fminnmp v17.2s, v28.2s, v15.2s", 0x2EAFC791U, "FMINNMP: 0x2EA0C400 | 17 | 28<<5 | 15<<16" },
	{ "fminnmp v18.2d, v29.2d, v0.2d", 0x6EE0C7B2U, "FMINNMP: 0x2EA0C400 | 18 | 29<<5 | 0<<16 | Q<<30 | 1<<22 (size)" },
	{ "fabd v19.2s, v30.2s, v1.2s", 0x2EA1D7D3U, "FABD: 0x2EA0D400 | 19 | 30<<5 | 1<<16" },
	{ "fabd v20.2d, v31.2d, v2.2d", 0x6EE2D7F4U, "FABD: 0x2EA0D400 | 20 | 31<<5 | 2<<16 | Q<<30 | 1<<22 (size)" },
	{ "fabd d21, d0, d3", 0x7EE3D415U, "FABD: 0x2EA0D400 | 0x50000000 (scalar) | 21 | 0<<5 | 3<<16 | 1<<22 (size)" },
	{ "fcmgt v22.2s, v1.2s, v4.2s", 0x2EA4E436U, "FCMGT: 0x2EA0E400 | 22 | 1<<5 | 4<<16" },
	{ "fcmgt v23.2d, v2.2d, v5.2d", 0x6EE5E457U, "FCMGT: 0x2EA0E400 | 23 | 2<<5 | 5<<16 | Q<<30 | 1<<22 (size)" },
	{ "fcmgt d24, d3, d6", 0x7EE6E478U, "FCMGT: 0x2EA0E400 | 0x50000000 (scalar) | 24 | 3<<5 | 6<<16 | 1<<22 (size)" },
	{ "facgt v25.2s, v4.2s, v7.2s", 0x2EA7EC99U, "FACGT: 0x2EA0EC00 | 25 | 4<<5 | 7<<16" },
	{ "facgt v26.2d, v5.2d, v8.2d", 0x6EE8ECBAU, "FACGT: 0x2EA0EC00 | 26 | 5<<5 | 8<<16 | Q<<30 | 1<<22 (size)" },
	{ "facgt d27, d6, d9", 0x7EE9ECDBU, "FACGT: 0x2EA0EC00 | 0x50000000 (scalar) | 27 | 6<<5 | 9<<16 | 1<<22 (size)" },
	{ "fminp v28.2s, v7.2s, v10.2s", 0x2EAAF4FCU, "FMINP: 0x2EA0F400 | 28 | 7<<5 | 10<<16" },
	{ "fminp v29.2d, v8.2d, v11.2d", 0x6EEBF51DU, "FMINP: 0x2EA0F400 | 29 | 8<<5 | 11<<16 | Q<<30 | 1<<22 (size)" },
	{ "fcmle v30.2s, v9.2s, v12.2s", 0x2E29E59EU, "FCMLE: 0x2E20E400 | 30 | 9<<16 | 12<<5" },
	{ "fcmle v31.2d, v10.2d, v13.2d", 0x6E6AE5BFU, "FCMLE: 0x2E20E400 | 31 | 10<<16 | 13<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcmle d0, d11, d14", 0x7E6BE5C0U, "FCMLE: 0x2E20E400 | 0x50000000 (scalar) | 0 | 11<<16 | 14<<5 | 1<<22 (size)" },
	{ "fcmlt v1.2s, v12.2s, v15.2s", 0x2EACE5E1U, "FCMLT: 0x2EA0E400 | 1 | 12<<16 | 15<<5" },
	{ "fcmlt v2.2d, v13.2d, v0.2d", 0x6EEDE402U, "FCMLT: 0x2EA0E400 | 2 | 13<<16 | 0<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcmlt d3, d14, d1", 0x7EEEE423U, "FCMLT: 0x2EA0E400 | 0x50000000 (scalar) | 3 | 14<<16 | 1<<5 | 1<<22 (size)" },
	{ "facle v4.2s, v15.2s, v2.2s", 0x2E2FEC44U, "FACLE: 0x2E20EC00 | 4 | 15<<16 | 2<<5" },
	{ "facle v5.2d, v16.2d, v3.2d", 0x6E70EC65U, "FACLE: 0x2E20EC00 | 5 | 16<<16 | 3<<5 | Q<<30 | 1<<22 (size)" },
	{ "facle d6, d17, d4", 0x7E71EC86U, "FACLE: 0x2E20EC00 | 0x50000000 (scalar) | 6 | 17<<16 | 4<<5 | 1<<22 (size)" },
	{ "faclt v7.2s, v18.2s, v5.2s", 0x2EB2ECA7U, "FACLT: 0x2EA0EC00 | 7 | 18<<16 | 5<<5" },
	{ "faclt v8.2d, v19.2d, v6.2d", 0x6EF3ECC8U, "FACLT: 0x2EA0EC00 | 8 | 19<<16 | 6<<5 | Q<<30 | 1<<22 (size)" },
	{ "faclt d9, d20, d7", 0x7EF4ECE9U, "FACLT: 0x2EA0EC00 | 0x50000000 (scalar) | 9 | 20<<16 | 7<<5 | 1<<22 (size)" },
	{ "fcmgt v10.2s, v21.2s, #0.0", 0x0EA0CAAAU, "FCMGT: 0x0EA0C800 | 10 | 21<<5" },
	{ "fcmgt v11.2d, v22.2d, #0.0", 0x4EE0CACBU, "FCMGT: 0x0EA0C800 | 11 | 22<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcmgt d12, d23, #0.0", 0x5EE0CAECU, "FCMGT: 0x0EA0C800 | 0x50000000 (scalar) | 12 | 23<<5 | 1<<22 (size)" },
	{ "fcmge v13.2s, v24.2s, #0.0", 0x2EA0CB0DU, "FCMGE: 0x2EA0C800 | 13 | 24<<5" },
	{ "fcmge v14.2d, v25.2d, #0.0", 0x6EE0CB2EU, "FCMGE: 0x2EA0C800 | 14 | 25<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcmge d15, d26, #0.0", 0x7EE0CB4FU, "FCMGE: 0x2EA0C800 | 0x50000000 (scalar) | 15 | 26<<5 | 1<<22 (size)" },
	{ "fcmeq v16.2s, v27.2s, #0.0", 0x0EA0DB70U, "FCMEQ: 0x0EA0D800 | 16 | 27<<5" },
	{ "fcmeq v17.2d, v28.2d, #0.0", 0x4EE0DB91U, "FCMEQ: 0x0EA0D800 | 17 | 28<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcmeq d18, d29, #0.0", 0x5EE0DBB2U, "FCMEQ: 0x0EA0D800 | 0x50000000 (scalar) | 18 | 29<<5 | 1<<22 (size)" },
	{ "fcmle v19.2s, v30.2s, #0.0", 0x2EA0DBD3U, "FCMLE: 0x2EA0D800 | 19 | 30<<5" },
	{ "fcmle v20.2d, v31.2d, #0.0", 0x6EE0DBF4U, "FCMLE: 0x2EA0D800 | 20 | 31<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcmle d21, d0, #0.0", 0x7EE0D815U, "FCMLE: 0x2EA0D800 | 0x50000000 (scalar) | 21 | 0<<5 | 1<<22 (size)" },
	{ "fcmlt v22.2s, v1.2s, #0.0", 0x0EA0E836U, "FCMLT: 0x0EA0E800 | 22 | 1<<5" },
	{ "fcmlt v23.2d, v2.2d, #0.0", 0x4EE0E857U, "FCMLT: 0x0EA0E800 | 23 | 2<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcmlt d24, d3, #0.0", 0x5EE0E878U, "FCMLT: 0x0EA0E800 | 0x50000000 (scalar) | 24 | 3<<5 | 1<<22 (size)" },
	{ "fabs v25.2s, v4.2s", 0x0EA0F899U, "FABS: 0x0EA0F800 | 25 | 4<<5" },
	{ "fabs v26.2d, v5.2d", 0x4EE0F8BAU, "FABS: 0x0EA0F800 | 26 | 5<<5 | Q<<30 | 1<<22 (size)" },
	{ "fneg v27.2s, v6.2s", 0x2EA0F8DBU, "FNEG: 0x2EA0F800 | 27 | 6<<5" },
	{ "fneg v28.2d, v7.2d", 0x6EE0F8FCU, "FNEG: 0x2EA0F800 | 28 | 7<<5 | Q<<30 | 1<<22 (size)" },
	{ "fsqrt v29.2s, v8.2s", 0x2EA1F91DU, "FSQRT: 0x2EA1F800 | 29 | 8<<5" },
	{ "fsqrt v30.2d, v9.2d", 0x6EE1F93EU, "FSQRT: 0x2EA1F800 | 30 | 9<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtn v31.4h, v10.4s", 0x0E21695FU, "FCVTN: 0x0E216800 | 31 | 10<<5" },
	{ "fcvtn v0.2s, v11.2d", 0x0E616960U, "FCVTN: 0x0E216800 | 0 | 11<<5 | 1<<22 (size)" },
	{ "fcvtn2 v1.4s, v12.2d", 0x4E616981U, "FCVTN2: 0x0E216800 | 1 | 12<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtl v2.4s, v13.4h", 0x0E2179A2U, "FCVTL: 0x0E217800 | 2 | 13<<5" },
	{ "fcvtl v3.2d, v14.2s", 0x0E6179C3U, "FCVTL: 0x0E217800 | 3 | 14<<5 | 1<<22 (size)" },
	{ "fcvtl2 v4.2d, v15.4s", 0x4E6179E4U, "FCVTL2: 0x0E217800 | 4 | 15<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtxn v5.2s, v16.2d", 0x2E616A05U, "FCVTXN: 0x2E216800 | 5 | 16<<5 | 1<<22 (size)" },
	{ "fcvtxn2 v6.4s, v17.2d", 0x6E616A26U, "FCVTXN2: 0x2E216800 | 6 | 17<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtxn s7, d18", 0x7E616A47U, "FCVTXN: 0x2E216800 | 0x50000000 (scalar) | 7 | 18<<5 | 1<<22 (size)" },
	{ "frintn v8.2s, v19.2s", 0x0E218A68U, "FRINTN: 0x0E218800 | 8 | 19<<5" },
	{ "frintn v9.2d, v20.2d", 0x4E618A89U, "FRINTN: 0x0E218800 | 9 | 20<<5 | Q<<30 | 1<<22 (size)" },
	{ "frintm v10.2s, v21.2s", 0x0E219AAAU, "FRINTM: 0x0E219800 | 10 | 21<<5" },
	{ "frintm v11.2d, v22.2d", 0x4E619ACBU, "FRINTM: 0x0E219800 | 11 | 22<<5 | Q<<30 | 1<<22 (size)" },
	{ "frintp v12.2s, v23.2s", 0x0EA18AECU, "FRINTP: 0x0EA18800 | 12 | 23<<5" },
	{ "frintp v13.2d, v24.2d", 0x4EE18B0DU, "FRINTP: 0x0EA18800 | 13 | 24<<5 | Q<<30 | 1<<22 (size)" },
	{ "frintz v14.2s, v25.2s", 0x0EA19B2EU, "FRINTZ: 0x0EA19800 | 14 | 25<<5" },
	{ "frintz v15.2d, v26.2d", 0x4EE19B4FU, "FRINTZ: 0x0EA19800 | 15 | 26<<5 | Q<<30 | 1<<22 (size)" },
	{ "frinta v16.2s, v27.2s", 0x2E218B70U, "FRINTA: 0x2E218800 | 16 | 27<<5" },
	{ "frinta v17.2d, v28.2d", 0x6E618B91U, "FRINTA: 0x2E218800 | 17 | 28<<5 | Q<<30 | 1<<22 (size)" },
	{ "frintx v18.2s, v29.2s", 0x2E219BB2U, "FRINTX: 0x2E219800 | 18 | 29<<5" },
	{ "frintx v19.2d, v30.2d", 0x6E619BD3U, "FRINTX: 0x2E219800 | 19 | 30<<5 | Q<<30 | 1<<22 (size)" },
	{ "frinti v20.2s, v31.2s", 0x2EA19BF4U, "FRINTI: 0x2EA19800 | 20 | 31<<5" },
	{ "frinti v21.2d, v0.2d", 0x6EE19815U, "FRINTI: 0x2EA19800 | 21 | 0<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtns v22.2s, v1.2s", 0x0E21A836U, "FCVTNS: 0x0E21A800 | 22 | 1<<5" },
	{ "fcvtns v23.2d, v2.2d", 0x4E61A857U, "FCVTNS: 0x0E21A800 | 23 | 2<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtns d24, d3", 0x5E61A878U, "FCVTNS: 0x0E21A800 | 0x50000000 (scalar) | 24 | 3<<5 | 1<<22 (size)" },
	{ "fcvtnu v25.2s, v4.2s", 0x2E21A899U, "FCVTNU: 0x2E21A800 | 25 | 4<<5" },
	{ "fcvtnu v26.2d, v5.2d", 0x6E61A8BAU, "FCVTNU: 0x2E21A800 | 26 | 5<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtnu d27, d6", 0x7E61A8DBU, "FCVTNU: 0x2E21A800 | 0x50000000 (scalar) | 27 | 6<<5 | 1<<22 (size)" },
	{ "fcvtms v28.2s, v7.2s", 0x0E21B8FCU, "FCVTMS: 0x0E21B800 | 28 | 7<<5" },
	{ "fcvtms v29.2d, v8.2d", 0x4E61B91DU, "FCVTMS: 0x0E21B800 | 29 | 8<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtms d30, d9", 0x5E61B93EU, "FCVTMS: 0x0E21B800 | 0x50000000 (scalar) | 30 | 9<<5 | 1<<22 (size)" },
	{ "fcvtmu v31.2s, v10.2s", 0x2E21B95FU, "FCVTMU: 0x2E21B800 | 31 | 10<<5" },
	{ "fcvtmu v0.2d, v11.2d", 0x6E61B960U, "FCVTMU: 0x2E21B800 | 0 | 11<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtmu d1, d12", 0x7E61B981U, "FCVTMU: 0x2E21B800 | 0x50000000 (scalar) | 1 | 12<<5 | 1<<22 (size)" },
	{ "fcvtas v2.2s, v13.2s", 0x0E21C9A2U, "FCVTAS: 0x0E21C800 | 2 | 13<<5" },
	{ "fcvtas v3.2d, v14.2d", 0x4E61C9C3U, "FCVTAS: 0x0E21C800 | 3 | 14<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtas d4, d15", 0x5E61C9E4U, "FCVTAS: 0x0E21C800 | 0x50000000 (scalar) | 4 | 15<<5 | 1<<22 (size)" },
	{ "fcvtau v5.2s, v16.2s", 0x2E21CA05U, "FCVTAU: 0x2E21C800 | 5 | 16<<5" },
	{ "fcvtau v6.2d, v17.2d", 0x6E61CA26U, "FCVTAU: 0x2E21C800 | 6 | 17<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtau d7, d18", 0x7E61CA47U, "FCVTAU: 0x2E21C800 | 0x50000000 (scalar) | 7 | 18<<5 | 1<<22 (size)" },
	{ "scvtf v8.2s, v19.2s", 0x0E21DA68U, "SCVTF: 0x0E21D800 | 8 | 19<<5" },
	{ "scvtf v9.2d, v20.2d", 0x4E61DA89U, "SCVTF: 0x0E21D800 | 9 | 20<<5 | Q<<30 | 1<<22 (size)" },
	{ "scvtf d10, d21", 0x5E61DAAAU, "SCVTF: 0x0E21D800 | 0x50000000 (scalar) | 10 | 21<<5 | 1<<22 (size)" },
	{ "ucvtf v11.2s, v22.2s", 0x2E21DACBU, "UCVTF: 0x2E21D800 | 11 | 22<<5" },
	{ "ucvtf v12.2d, v23.2d", 0x6E61DAECU, "UCVTF: 0x2E21D800 | 12 | 23<<5 | Q<<30 | 1<<22 (size)" },
	{ "ucvtf d13, d24", 0x7E61DB0DU, "UCVTF: 0x2E21D800 | 0x50000000 (scalar) | 13 | 24<<5 | 1<<22 (size)" },
	{ "fcvtps v14.2s, v25.2s", 0x0EA1AB2EU, "FCVTPS: 0x0EA1A800 | 14 | 25<<5" },
	{ "fcvtps v15.2d, v26.2d", 0x4EE1AB4FU, "FCVTPS: 0x0EA1A800 | 15 | 26<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtps d16, d27", 0x5EE1AB70U, "FCVTPS: 0x0EA1A800 | 0x50000000 (scalar) | 16 | 27<<5 | 1<<22 (size)" },
	{ "fcvtpu v17.2s, v28.2s", 0x2EA1AB91U, "FCVTPU: 0x2EA1A800 | 17 | 28<<5" },
	{ "fcvtpu v18.2d, v29.2d", 0x6EE1ABB2U, "FCVTPU: 0x2EA1A800 | 18 | 29<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtpu d19, d30", 0x7EE1ABD3U, "FCVTPU: 0x2EA1A800 | 0x50000000 (scalar) | 19 | 30<<5 | 1<<22 (size)" },
	{ "fcvtzs v20.2s, v31.2s", 0x0EA1BBF4U, "FCVTZS: 0x0EA1B800 | 20 | 31<<5" },
	{ "fcvtzs v21.2d, v0.2d", 0x4EE1B815U, "FCVTZS: 0x0EA1B800 | 21 | 0<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtzs d22, d1", 0x5EE1B836U, "FCVTZS: 0x0EA1B800 | 0x50000000 (scalar) | 22 | 1<<5 | 1<<22 (size)" },
	{ "fcvtzu v23.2s, v2.2s", 0x2EA1B857U, "FCVTZU: 0x2EA1B800 | 23 | 2<<5" },
	{ "fcvtzu v24.2d, v3.2d", 0x6EE1B878U, "FCVTZU: 0x2EA1B800 | 24 | 3<<5 | Q<<30 | 1<<22 (size)" },
	{ "fcvtzu d25, d4", 0x7EE1B899U, "FCVTZU: 0x2EA1B800 | 0x50000000 (scalar) | 25 | 4<<5 | 1<<22 (size)" },
	{ "urecpe v26.2s, v5.2s", 0x0EA1C8BAU, "URECPE: 0x0EA1C800 | 26 | 5<<5" },
	{ "urecpe v27.4s, v6.4s", 0x4EA1C8DBU, "URECPE: 0x0EA1C800 | 27 | 6<<5 | Q<<30" },
	{ "ursqrte v28.2s, v7.2s", 0x2EA1C8FCU, "URSQRTE: 0x2EA1C800 | 28 | 7<<5" },
	{ "ursqrte v29.4s, v8.4s", 0x6EA1C91DU, "URSQRTE: 0x2EA1C800 | 29 | 8<<5 | Q<<30" },
	{ "frecpe v30.2s, v9.2s", 0x0EA1D93EU, "FRECPE: 0x0EA1D800 | 30 | 9<<5" },
	{ "frecpe v31.2d, v10.2d", 0x4EE1D95FU, "FRECPE: 0x0EA1D800 | 31 | 10<<5 | Q<<30 | 1<<22 (size)" },
	{ "frecpe d0, d11", 0x5EE1D960U, "FRECPE: 0x0EA1D800 | 0x50000000 (scalar) | 0 | 11<<5 | 1<<22 (size)" },
	{ "frsqrte v1.2s, v12.2s", 0x2EA1D981U, "FRSQRTE: 0x2EA1D800 | 1 | 12<<5" },
	{ "frsqrte v2.2d, v13.2d", 0x6EE1D9A2U, "FRSQRTE: 0x2EA1D800 | 2 | 13<<5 | Q<<30 | 1<<22 (size)" },
	{ "frsqrte d3, d14", 0x7EE1D9C3U, "FRSQRTE: 0x2EA1D800 | 0x50000000 (scalar) | 3 | 14<<5 | 1<<22 (size)" },
	{ "frecpx d4, d15", 0x5EE1F9E4U, "FRECPX: 0x0EA1F800 | 0x50000000 (scalar) | 4 | 15<<5 | 1<<22 (size)" },
	{ "scvtf v5.2s, v16.2s, #3", 0x0F3DE605U, "SCVTF: 0x0F00E400 | 5 | 16<<5 | 0x3D0000 (SHR)" },
	{ "scvtf v6.2d, v17.2d, #3", 0x4F7DE626U, "SCVTF: 0x0F00E400 | 6 | 17<<5 | Q<<30 | 0x7D0000 (SHR)" },
	{ "scvtf d7, d18, #3", 0x5F7DE647U, "SCVTF: 0x0F00E400 | 0x50000000 (scalar) | 7 | 18<<5 | 0x7D0000 (SHR)" },
	{ "ucvtf v8.2s, v19.2s, #3", 0x2F3DE668U, "UCVTF: 0x2F00E400 | 8 | 19<<5 | 0x3D0000 (SHR)" },
	{ "ucvtf v9.2d, v20.2d, #3", 0x6F7DE689U, "UCVTF: 0x2F00E400 | 9 | 20<<5 | Q<<30 | 0x7D0000 (SHR)" },
	{ "ucvtf d10, d21, #3", 0x7F7DE6AAU, "UCVTF: 0x2F00E400 | 0x50000000 (scalar) | 10 | 21<<5 | 0x7D0000 (SHR)" },
	{ "fcvtzs v11.2s, v22.2s, #3", 0x0F3DFECBU, "FCVTZS: 0x0F00FC00 | 11 | 22<<5 | 0x3D0000 (SHR)" },
	{ "fcvtzs v12.2d, v23.2d, #3", 0x4F7DFEECU, "FCVTZS: 0x0F00FC00 | 12 | 23<<5 | Q<<30 | 0x7D0000 (SHR)" },
	{ "fcvtzs v0.4s, v1.4s, #32", 0x4F20FC20U, "FCVTZS by the width: 0x0F00FC00 | 1<<5 | Q<<30 | 0x200000 (SHR)" },
	{ "fcvtzs d13, d24, #3", 0x5F7DFF0DU, "FCVTZS: 0x0F00FC00 | 0x50000000 (scalar) | 13 | 24<<5 | 0x7D0000 (SHR)" },
	{ "fcvtzu v14.2s, v25.2s, #3", 0x2F3DFF2EU, "FCVTZU: 0x2F00FC00 | 14 | 25<<5 | 0x3D0000 (SHR)" },
	{ "fcvtzu v15.2d, v26.2d, #3", 0x6F7DFF4FU, "FCVTZU: 0x2F00FC00 | 15 | 26<<5 | Q<<30 | 0x7D0000 (SHR)" },
	{ "fcvtzu d16, d27, #3", 0x7F7DFF70U, "FCVTZU: 0x2F00FC00 | 0x50000000 (scalar) | 16 | 27<<5 | 0x7D0000 (SHR)" },
	{ "fmaxnmv s17, v28.4s", 0x6E30CB91U, "FMAXNMV: 0x2E30C800 | 17 | 28<<5 | Q<<30" },
	{ "fmaxv s18, v29.4s", 0x6E30FBB2U, "FMAXV: 0x2E30F800 | 18 | 29<<5 | Q<<30" },
	{ "fminnmv s19, v30.4s", 0x6EB0CBD3U, "FMINNMV: 0x2EB0C800 | 19 | 30<<5 | Q<<30" },
	{ "fminv s20, v31.4s", 0x6EB0FBF4U, "FMINV: 0x2EB0F800 | 20 | 31<<5 | Q<<30" },
	{ "fmaxnmp s21, v0.2s", 0x7E30C815U, "FMAXNMP: 0x7E30C800 | 21 | 0<<5" },
	{ "fmaxnmp d22, v1.2d", 0x7E70C836U, "FMAXNMP: 0x7E30C800 | 22 | 1<<5 | 1<<22 (size)" },
	{ "faddp s23, v2.2s", 0x7E30D857U, "FADDP: 0x7E30D800 | 23 | 2<<5" },
	{ "faddp d24, v3.2d", 0x7E70D878U, "FADDP: 0x7E30D800 | 24 | 3<<5 | 1<<22 (size)" },
	{ "fmaxp s25, v4.2s", 0x7E30F899U, "FMAXP: 0x7E30F800 | 25 | 4<<5" },
	{ "fmaxp d26, v5.2d", 0x7E70F8BAU, "FMAXP: 0x7E30F800 | 26 | 5<<5 | 1<<22 (size)" },
	{ "fminnmp s27, v6.2s", 0x7EB0C8DBU, "FMINNMP: 0x7EB0C800 | 27 | 6<<5" },
	{ "fminnmp d28, v7.2d", 0x7EF0C8FCU, "FMINNMP: 0x7EB0C800 | 28 | 7<<5 | 1<<22 (size)" },
	{ "fminp s29, v8.2s", 0x7EB0F91DU, "FMINP: 0x7EB0F800 | 29 | 8<<5" },
	{ "fminp d30, v9.2d", 0x7EF0F93EU, "FMINP: 0x7EB0F800 | 30 | 9<<5 | 1<<22 (size)" }
};

/*
 * The instructions that leave a relocation: branches, addresses, the low 12 bits of an address, the GOT and the thread-local storage.
 */
static const struct a64_reloc_vector reloc_vectors[] = {
	{ "bl foo", 0x94000000U, 283, 0, "foo", "BL imm26=0, R_AARCH64_CALL26 (283): 0x94000000" },
	{ "b foo", 0x14000000U, 282, 0, "foo", "B imm26=0, R_AARCH64_JUMP26 (282): 0x14000000" },
	{ "b foo+8", 0x14000000U, 282, 8, "foo", "B with an addend: 0x14000000" },
	{ "bl foo-4", 0x94000000U, 283, -4, "foo", "BL with a negative addend: 0x94000000" },
	{ "b.ne foo", 0x54000001U, 280, 0, "foo", "B.cond NE, R_AARCH64_CONDBR19 (280): 0x54000000 | 1" },
	{ "cbz x3, foo", 0xB4000003U, 280, 0, "foo", "CBZ 64-bit, CONDBR19: 0xB4000000 | 3" },
	{ "cbnz w4, foo", 0x35000004U, 280, 0, "foo", "CBNZ 32-bit, CONDBR19: 0x35000000 | 4" },
	{ "tbz x3, #5, foo", 0x36280003U, 279, 0, "foo", "TBZ, R_AARCH64_TSTBR14 (279): 0x36000000 | 5<<19 | 3" },
	{ "tbnz w3, #1, foo+8", 0x37080003U, 279, 8, "foo", "TBNZ with an addend: 0x37000000 | 1<<19 | 3" },
	{ "adr x5, foo", 0x10000005U, 274, 0, "foo", "ADR, R_AARCH64_ADR_PREL_LO21 (274): 0x10000000 | 5" },
	{ "adrp x5, foo", 0x90000005U, 275, 0, "foo", "ADRP, R_AARCH64_ADR_PREL_PG_HI21 (275): 0x90000000 | 5" },
	{ "adrp x5, foo+4096", 0x90000005U, 275, 4096, "foo", "ADRP with an addend: 0x90000000 | 5" },
	{ "adrp x6, :got:foo", 0x90000006U, 311, 0, "foo", "ADRP of the GOT page, R_AARCH64_ADR_GOT_PAGE (311): 0x90000000 | 6" },
	{ "ldr x6, [x6, :got_lo12:foo]", 0xF94000C6U, 312, 0, "foo", "LDR 64-bit with the GOT offset, R_AARCH64_LD64_GOT_LO12_NC (312): 0xF9400000 | 6<<5 | 6" },
	{ "ldr x6, [x6, #:got_lo12:foo]", 0xF94000C6U, 312, 0, "foo", "the same with the optional #: 0xF9400000 | 6<<5 | 6" },
	{ "str x0, [x1, :got_lo12:foo]", 0xF9000020U, 312, 0, "foo", "STR 64-bit takes the GOT offset too: 0xF9000000 | 1<<5 | 0" },
	{ "str x0, [x1, :gottprel_lo12:foo]", 0xF9000020U, 542, 0, "foo", "and the initial-exec slot: 0xF9000000 | 1<<5 | 0" },
	{ "add x1, x2, :lo12:foo", 0x91000041U, 277, 0, "foo", "ADD (immediate), R_AARCH64_ADD_ABS_LO12_NC (277): 0x91000000 | 2<<5 | 1" },
	{ "add x1, x2, #:lo12:foo", 0x91000041U, 277, 0, "foo", "ADD with #:lo12:: 0x91000000 | 2<<5 | 1" },
	{ "add x1, x2, :lo12:foo+16", 0x91000041U, 277, 16, "foo", "ADD with an addend: 0x91000000 | 2<<5 | 1" },
	{ "ldrb w1, [x2, :lo12:foo]", 0x39400041U, 278, 0, "foo", "LDRB, R_AARCH64_LDST8_ABS_LO12_NC (278): 0x39400000 | 2<<5 | 1" },
	{ "strb w1, [x2, :lo12:foo]", 0x39000041U, 278, 0, "foo", "STRB, LDST8: 0x39000000 | 2<<5 | 1" },
	{ "ldrh w1, [x2, :lo12:foo]", 0x79400041U, 284, 0, "foo", "LDRH, R_AARCH64_LDST16_ABS_LO12_NC (284): 0x79400000 | 2<<5 | 1" },
	{ "strh w1, [x2, :lo12:foo]", 0x79000041U, 284, 0, "foo", "STRH, LDST16: 0x79000000 | 2<<5 | 1" },
	{ "ldr w1, [x2, :lo12:foo]", 0xB9400041U, 285, 0, "foo", "LDR 32-bit, R_AARCH64_LDST32_ABS_LO12_NC (285): 0xB9400000 | 2<<5 | 1" },
	{ "ldr s1, [x2, :lo12:foo]", 0xBD400041U, 285, 0, "foo", "LDR single, LDST32: 0xBD400000 | 2<<5 | 1" },
	{ "ldr x1, [x2, :lo12:foo]", 0xF9400041U, 286, 0, "foo", "LDR 64-bit, R_AARCH64_LDST64_ABS_LO12_NC (286): 0xF9400000 | 2<<5 | 1" },
	{ "str d1, [x2, :lo12:foo]", 0xFD000041U, 286, 0, "foo", "STR double, LDST64: 0xFD000000 | 2<<5 | 1" },
	{ "ldr q1, [x2, #:lo12:foo]", 0x3DC00041U, 299, 0, "foo", "LDR quad, R_AARCH64_LDST128_ABS_LO12_NC (299): 0x3DC00000 | 2<<5 | 1" },
	{ "str q1, [x2, :lo12:foo+16]", 0x3D800041U, 299, 16, "foo", "STR quad with an addend: 0x3D800000 | 2<<5 | 1" },
	{ "adrp x0, :tlsgd:foo", 0x90000000U, 513, 0, "foo", "ADRP of the general-dynamic entry, R_AARCH64_TLSGD_ADR_PAGE21 (513): 0x90000000 | 0" },
	{ "add x0, x0, :tlsgd_lo12:foo", 0x91000000U, 514, 0, "foo", "ADD, R_AARCH64_TLSGD_ADD_LO12_NC (514): 0x91000000 | 0<<5 | 0" },
	{ "add w0, w1, :lo12:foo", 0x11000020U, 277, 0, "foo", "the 32-bit ADD: 0x11000000 | 1<<5 | 0" },
	{ "add sp, x1, #:lo12:foo", 0x9100003FU, 277, 0, "foo", "ADD into sp: 0x91000000 | 1<<5 | 31" },
	{ "add x0, sp, :tprel_lo12_nc:foo", 0x910003E0U, 551, 0, "foo", "ADD from sp: 0x91000000 | 31<<5 | 0" },
	{ "adrp x1, :gottprel:foo", 0x90000001U, 541, 0, "foo", "ADRP of the initial-exec slot, R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21 (541): 0x90000000 | 1" },
	{ "ldr x1, [x1, #:gottprel_lo12:foo]", 0xF9400021U, 542, 0, "foo", "LDR 64-bit, R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC (542): 0xF9400000 | 1<<5 | 1" },
	{ "add x1, x2, #:tprel_hi12:foo, lsl #12", 0x91400041U, 549, 0, "foo", "ADD with sh=1, R_AARCH64_TLSLE_ADD_TPREL_HI12 (549): 0x91400000 | 2<<5 | 1" },
	{ "add x1, x2, :tprel_hi12:foo, lsl #12", 0x91400041U, 549, 0, "foo", "the same without the #: 0x91400000 | 2<<5 | 1" },
	{ "add x0, x1, #:tprel_hi12:foo", 0x91400020U, 549, 0, "foo", "tprel_hi12 without lsl #12 sets sh=1 all the same: 0x91400000 | 1<<5" },
	{ "add w0, w1, :tprel_hi12:foo", 0x11400020U, 549, 0, "foo", "the 32-bit form: 0x11000000 | 1<<22 | 1<<5" },
	{ "add x1, x2, #:tprel_lo12_nc:foo", 0x91000041U, 551, 0, "foo", "ADD, R_AARCH64_TLSLE_ADD_TPREL_LO12_NC (551): 0x91000000 | 2<<5 | 1" },
	{ "ldrb w1, [x2, #:tprel_lo12_nc:foo]", 0x39400041U, 553, 0, "foo", "LDRB, R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC (553): 0x39400000 | 2<<5 | 1" },
	{ "ldrh w1, [x2, #:tprel_lo12_nc:foo]", 0x79400041U, 555, 0, "foo", "LDRH, TLSLE_LDST16_TPREL_LO12_NC (555): 0x79400000 | 2<<5 | 1" },
	{ "ldr w1, [x2, #:tprel_lo12_nc:foo]", 0xB9400041U, 557, 0, "foo", "LDR 32-bit, TLSLE_LDST32_TPREL_LO12_NC (557): 0xB9400000 | 2<<5 | 1" },
	{ "ldr x1, [x2, #:tprel_lo12_nc:foo]", 0xF9400041U, 559, 0, "foo", "LDR 64-bit, TLSLE_LDST64_TPREL_LO12_NC (559): 0xF9400000 | 2<<5 | 1" },
	{ "ldr x5, foo", 0x58000005U, 273, 0, "foo", "LDR (literal) 64-bit, R_AARCH64_LD_PREL_LO19 (273): 0x58000000 | 5" },
	{ "ldr s1, foo", 0x1C000001U, 273, 0, "foo", "LDR (literal) single: 0x1C000000 | 1" },
	{ "ldr d2, foo", 0x5C000002U, 273, 0, "foo", "LDR (literal) double: 0x5C000000 | 2" },
	{ "ldr q3, foo+16", 0x9C000003U, 273, 16, "foo", "LDR (literal) quad with an addend: 0x9C000000 | 3" },
	{ "ldrsw x4, foo", 0x98000004U, 273, 0, "foo", "LDRSW (literal): 0x98000000 | 4" },
	{ "prfm pldl1keep, foo", 0xD8000000U, 273, 0, "foo", "PRFM (literal): 0xD8000000 | 0" },
	{ "prfm #5, foo", 0xD8000005U, 273, 0, "foo", "PRFM (literal) of the operation 5" },
	{ "b.nv foo", 0x5400000FU, 280, 0, "foo", "B.cond NV: 0x54000000 | 15" },
	{ "bnv foo", 0x5400000FU, 280, 0, "foo", "the same without the dot" },

	/* The parts of an address: movz is 0xD2800000, movk 0xF2800000 and movn 0x92800000 for x registers, with the group in hw, bits 22:21. */
	{ "movz x0, :abs_g0:foo", 0xD2800000U, 263, 0, "foo", "MOVZ, R_AARCH64_MOVW_UABS_G0 (263)" },
	{ "movk x1, #:abs_g0_nc:foo", 0xF2800001U, 264, 0, "foo", "MOVK, MOVW_UABS_G0_NC (264): 0xF2800000 | 1" },
	{ "movz x2, #:abs_g1:foo+8", 0xD2A00002U, 265, 8, "foo", "MOVZ, MOVW_UABS_G1 (265), hw 1: 0xD2800000 | 1<<21 | 2" },
	{ "movk w3, :abs_g1_nc:foo", 0x72A00003U, 266, 0, "foo", "MOVK of a w register, MOVW_UABS_G1_NC (266): 0x72800000 | 1<<21 | 3" },
	{ "movz x4, :abs_g2:foo", 0xD2C00004U, 267, 0, "foo", "MOVZ, MOVW_UABS_G2 (267), hw 2: 0xD2800000 | 2<<21 | 4" },
	{ "movk x5, :abs_g2_nc:foo", 0xF2C00005U, 268, 0, "foo", "MOVK, MOVW_UABS_G2_NC (268): 0xF2800000 | 2<<21 | 5" },
	{ "movn x6, :abs_g3:foo", 0x92E00006U, 269, 0, "foo", "MOVN, MOVW_UABS_G3 (269), hw 3: 0x92800000 | 3<<21 | 6" },

	/* The TLS descriptor and the checked thread offsets: the types step by two from the 8-bit access to the 64-bit one. */
	{ "adrp x0, :tlsdesc:foo", 0x90000000U, 562, 0, "foo", "ADRP, R_AARCH64_TLSDESC_ADR_PAGE21 (562)" },
	{ "ldr x1, [x0, :tlsdesc_lo12:foo]", 0xF9400001U, 563, 0, "foo", "LDR, TLSDESC_LD64_LO12 (563): 0xF9400000 | 1" },
	{ "add x0, x0, :tlsdesc_lo12:foo", 0x91000000U, 564, 0, "foo", "ADD, TLSDESC_ADD_LO12 (564)" },
	{ "add x1, x2, #:tprel_lo12:foo", 0x91000041U, 550, 0, "foo", "ADD, TLSLE_ADD_TPREL_LO12 (550): 0x91000000 | 2<<5 | 1" },
	{ "ldrb w1, [x2, :tprel_lo12:foo]", 0x39400041U, 552, 0, "foo", "LDRB, TLSLE_LDST8_TPREL_LO12 (552)" },
	{ "ldrh w1, [x2, :tprel_lo12:foo]", 0x79400041U, 554, 0, "foo", "LDRH, TLSLE_LDST16_TPREL_LO12 (554)" },
	{ "ldr w1, [x2, :tprel_lo12:foo]", 0xB9400041U, 556, 0, "foo", "LDR 32-bit, TLSLE_LDST32_TPREL_LO12 (556)" },
	{ "ldr x1, [x2, :tprel_lo12:foo]", 0xF9400041U, 558, 0, "foo", "LDR 64-bit, TLSLE_LDST64_TPREL_LO12 (558)" },
	{ "add x1, x2, :dtprel_lo12:foo+4", 0x91000041U, 529, 4, "foo", "ADD, TLSLD_ADD_DTPREL_LO12 (529)" },
	{ "ldrb w1, [x2, :dtprel_lo12:foo]", 0x39400041U, 531, 0, "foo", "LDRB, TLSLD_LDST8_DTPREL_LO12 (531)" },
	{ "ldrh w1, [x2, :dtprel_lo12:foo]", 0x79400041U, 533, 0, "foo", "LDRH, TLSLD_LDST16_DTPREL_LO12 (533)" },
	{ "ldr s1, [x2, :dtprel_lo12:foo]", 0xBD400041U, 535, 0, "foo", "LDR single, TLSLD_LDST32_DTPREL_LO12 (535): 0xBD400000 | 2<<5 | 1" },
	{ "str x1, [x2, :dtprel_lo12:foo]", 0xF9000041U, 537, 0, "foo", "STR 64-bit, TLSLD_LDST64_DTPREL_LO12 (537): 0xF9000000 | 2<<5 | 1" },
	{ "ldr d1, [x2, :got_lo12:foo]", 0xFD400041U, 312, 0, "foo", "LDR double of the GOT entry, LD64_GOT_LO12_NC (312): 0xFD400000 | 2<<5 | 1" }
};
/*
 * One value of a bitmask immediate and the fields worked out for it by hand.
 */
struct logical_case {
	uint64_t value;
	unsigned width;			/* 32 or 64 */
	unsigned n;
	unsigned immr;
	unsigned imms;
	const char *derivation;
};

/*
 * The bitmask immediates, each a run of ones of "count" bits, rotated right by immr within an element of
 * 2, 4, 8, 16, 32 or 64 bits and replicated over the register; N is 1 for the 64-bit element, and imms is
 * the element's size marker (0b11110x, 0b1110xx, 0b110xxx, 0b10xxxx, 0b0xxxxx, none) followed by count - 1.
 */
static const struct logical_case logical_cases[] = {
	{ 0xFFUL, 64, 1, 0, 7, "element 64, 8 ones, rotation 0" },
	{ 0xFFFFUL, 64, 1, 0, 15, "element 64, 16 ones" },
	{ 0xFFFFFFFFUL, 64, 1, 0, 31, "element 64, 32 ones" },
	{ 0xFFFFFFFFFFFFFFF0UL, 64, 1, 60, 59, "60 ones rotated right by 60" },
	{ 0xFFFFFFFFFFFFFFFEUL, 64, 1, 63, 62, "63 ones rotated right by 63" },
	{ 0x7FFFFFFFFFFFFFFFUL, 64, 1, 0, 62, "63 ones" },
	{ 0x8000000000000000UL, 64, 1, 1, 0, "1 one rotated right by 1" },
	{ 0x1UL, 64, 1, 0, 0, "1 one" },
	{ 0x5555555555555555UL, 64, 0, 0, 0x3C, "element 2: 0b01 repeated, imms 0b111100" },
	{ 0xAAAAAAAAAAAAAAAAUL, 64, 0, 1, 0x3C, "element 2: 0b10 is 0b01 rotated right by 1" },
	{ 0x3333333333333333UL, 64, 0, 0, 0x39, "element 4, 2 ones: imms 0b111001" },
	{ 0x1111111111111111UL, 64, 0, 0, 0x38, "element 4, 1 one: imms 0b111000" },
	{ 0x6666666666666666UL, 64, 0, 3, 0x39, "element 4: 0b0110 is 0b0011 rotated right by 3" },
	{ 0x0F0F0F0F0F0F0F0FUL, 64, 0, 0, 0x33, "element 8, 4 ones: imms 0b110011" },
	{ 0xF0F0F0F0F0F0F0F0UL, 64, 0, 4, 0x33, "element 8: 0xF0 is 0x0F rotated right by 4" },
	{ 0x00FF00FF00FF00FFUL, 64, 0, 0, 0x27, "element 16, 8 ones: imms 0b100111" },
	{ 0xFF00FF00FF00FF00UL, 64, 0, 8, 0x27, "element 16: 0xFF00 is 0x00FF rotated right by 8" },
	{ 0x0000FFFF0000FFFFUL, 64, 0, 0, 0x0F, "element 32, 16 ones: imms 0b001111" },
	{ 0xFFFF0000FFFF0000UL, 64, 0, 16, 0x0F, "element 32: 0xFFFF0000 is 0x0000FFFF rotated right by 16" },
	{ 0x0000000100000001UL, 64, 0, 0, 0x00, "element 32, 1 one" },
	{ 0x0003FFF000000000UL, 64, 1, 28, 13, "14 ones at bits 36 to 49: rotated right by 28 (64 - 36)" },
	{ 0xFFUL, 32, 0, 0, 7, "32-bit: element 32, 8 ones" },
	{ 0x7FFFFFFFUL, 32, 0, 0, 30, "32-bit: 31 ones" },
	{ 0x80000000UL, 32, 0, 1, 0, "32-bit: 1 one rotated right by 1" },
	{ 0xFFFFFFFEUL, 32, 0, 31, 30, "32-bit: 31 ones rotated right by 31" },
	{ 0x55555555UL, 32, 0, 0, 0x3C, "32-bit: element 2" },
	{ 0xFF00FF00UL, 32, 0, 8, 0x27, "32-bit: element 16, 0xFF00 is 0x00FF rotated right by 8" },
	{ 0xF0F0F0F0UL, 32, 0, 4, 0x33, "32-bit: element 8, 0xF0 is 0x0F rotated right by 4" },
	{ 0x0000FFFFUL, 32, 0, 0, 15, "32-bit: element 32, 16 ones" },
	{ 0xFFFF0000UL, 32, 0, 16, 15, "32-bit: 16 ones rotated right by 16" },
	{ 0x1234567800000FFFUL, 32, 0, 0, 11, "the upper 32 bits are not looked at: 0xFFF is 12 ones" }
};

/*
 * Values that no bitmask immediate holds: the empty and the full value, runs that are not contiguous, and repeats that break off.
 */
static const uint64_t logical_refused64[] = {
	0x0UL, 0xFFFFFFFFFFFFFFFFUL, 0x5UL, 0x1234UL, 0x0123456789ABCDEFUL, 0xFFFF00000000FFFEUL, 0x9UL,
	0x00FF00FF00FF00FEUL, 0x5555555555555554UL, 0x1234567812345678UL
};

/*
 * One value of an add or subtract immediate, whether it has a form, and the fields.
 */
struct add_case {
	uint64_t value;
	int ok;
	unsigned imm12;
	unsigned shift12;
};

/*
 * The immediates of add and sub: 0 to 4095 as they are, and multiples of 4096 up to 0xFFF000 shifted left by 12.
 */
static const struct add_case add_cases[] = {
	{ 0, 1, 0, 0 },
	{ 1, 1, 1, 0 },
	{ 4095, 1, 4095, 0 },
	{ 4096, 1, 1, 1 },
	{ 8192, 1, 2, 1 },
	{ 0xFFF000, 1, 0xFFF, 1 },
	{ 4097, 0, 0, 0 },
	{ 0x1800, 0, 0, 0 },
	{ 0x2800, 0, 0, 0 },
	{ 0x7FF800, 0, 0, 0 },
	{ 0x800000, 1, 0x800, 1 },
	{ 0x1001000, 0, 0, 0 },
	{ 0x1000000, 0, 0, 0 },
	{ 0xFFF001, 0, 0, 0 },
	{ 0xFFFFFFFFFFFFFFFFUL, 0, 0, 0 },
	{ 0x100000000UL, 0, 0, 0 }
};

/*
 * One relocation type applied to a word: the field it writes, or the refusal.
 */
struct patch_case {
	uint32_t type;
	uint32_t before;		/* the word before, with every bit of the field set to see it cleared */
	int64_t value;
	int ok;
	uint32_t after;			/* the word after a success */
	const char *derivation;
};

/*
 * The relocation types written into a field, at their boundaries.  A field is replaced whole: "before" has ones in it.
 * imm26 is bits 25:0, imm19 bits 23:5, imm14 bits 18:5, immlo bits 30:29 with immhi bits 23:5, imm12 bits 21:10.
 */
static const struct patch_case patch_cases[] = {
	{ ZC_R_AARCH64_CALL26, 0x94000000U, 4, 1, 0x94000001U, "BL: 4 bytes is imm26 = 1" },
	{ ZC_R_AARCH64_CALL26, 0x94000000U, -4, 1, 0x97FFFFFFU, "BL: -4 bytes is imm26 = 0x3FFFFFF" },
	{ ZC_R_AARCH64_CALL26, 0x97FFFFFFU, 0, 1, 0x94000000U, "BL: the field is replaced" },
	{ ZC_R_AARCH64_CALL26, 0x94000000U, 134217724, 1, 0x95FFFFFFU, "BL: the largest forward offset 2^27 - 4 is imm26 = 0x1FFFFFF" },
	{ ZC_R_AARCH64_CALL26, 0x94000000U, -134217728, 1, 0x96000000U, "BL: the largest backward offset -2^27 is imm26 = 0x2000000" },
	{ ZC_R_AARCH64_CALL26, 0x94000000U, 134217728, 0, 0, "BL: 2^27 is out of range" },
	{ ZC_R_AARCH64_CALL26, 0x94000000U, -134217732, 0, 0, "BL: -2^27 - 4 is out of range" },
	{ ZC_R_AARCH64_CALL26, 0x94000000U, 2, 0, 0, "BL: a misaligned offset" },
	{ ZC_R_AARCH64_JUMP26, 0x14000000U, 8, 1, 0x14000002U, "B: 8 bytes is imm26 = 2" },
	{ ZC_R_AARCH64_JUMP26, 0x14000000U, -134217728, 1, 0x16000000U, "B: -2^27" },
	{ ZC_R_AARCH64_JUMP26, 0x14000000U, 134217728, 0, 0, "B: 2^27 is out of range" },
	{ ZC_R_AARCH64_CONDBR19, 0x54000001U, 4, 1, 0x54000021U, "B.cond: 4 bytes is imm19 = 1 at bit 5, the condition kept" },
	{ ZC_R_AARCH64_CONDBR19, 0x54000001U, -4, 1, 0x54FFFFE1U, "B.cond: -4 bytes is imm19 = 0x7FFFF" },
	{ ZC_R_AARCH64_CONDBR19, 0x54000001U, 1048572, 1, 0x547FFFE1U, "B.cond: the largest forward offset 2^20 - 4 is imm19 = 0x3FFFF" },
	{ ZC_R_AARCH64_CONDBR19, 0x54000001U, -1048576, 1, 0x54800001U, "B.cond: the largest backward offset -2^20 is imm19 = 0x40000" },
	{ ZC_R_AARCH64_CONDBR19, 0x54000001U, 1048576, 0, 0, "B.cond: 2^20 is out of range" },
	{ ZC_R_AARCH64_CONDBR19, 0x54000001U, -1048580, 0, 0, "B.cond: -2^20 - 4 is out of range" },
	{ ZC_R_AARCH64_CONDBR19, 0x54000001U, 6, 0, 0, "B.cond: a misaligned offset" },
	{ ZC_R_AARCH64_TSTBR14, 0xB6000003U, 8, 1, 0xB6000043U, "TBZ: 8 bytes is imm14 = 2 at bit 5" },
	{ ZC_R_AARCH64_TSTBR14, 0xB6000003U, 32764, 1, 0xB603FFE3U, "TBZ: the largest forward offset 2^15 - 4 is imm14 = 0x1FFF" },
	{ ZC_R_AARCH64_TSTBR14, 0xB6000003U, -32768, 1, 0xB6040003U, "TBZ: the largest backward offset -2^15 is imm14 = 0x2000" },
	{ ZC_R_AARCH64_TSTBR14, 0xB6000003U, 32768, 0, 0, "TBZ: 2^15 is out of range" },
	{ ZC_R_AARCH64_TSTBR14, 0xB6000003U, -32772, 0, 0, "TBZ: -2^15 - 4 is out of range" },
	{ ZC_R_AARCH64_ADR_PREL_LO21, 0x10000007U, 5, 1, 0x30000027U, "ADR: 5 bytes is immlo = 1 (bits 1:0), immhi = 1 (bits 20:2)" },
	{ ZC_R_AARCH64_ADR_PREL_LO21, 0x10000007U, -1, 1, 0x70FFFFE7U, "ADR: -1 is immlo = 3, immhi = 0x7FFFF" },
	{ ZC_R_AARCH64_ADR_PREL_LO21, 0x10000007U, 1048575, 1, 0x707FFFE7U, "ADR: the largest forward offset 2^20 - 1: immlo = 3, immhi = 0x3FFFF" },
	{ ZC_R_AARCH64_ADR_PREL_LO21, 0x10000007U, -1048576, 1, 0x10800007U, "ADR: the largest backward offset -2^20: immlo = 0, immhi = 0x40000" },
	{ ZC_R_AARCH64_ADR_PREL_LO21, 0x10000007U, 1048576, 0, 0, "ADR: 2^20 is out of range" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21, 0x90000007U, 4096, 1, 0xB0000007U, "ADRP: one page is imm = 1: immlo = 1" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21, 0x90000007U, 8192, 1, 0xD0000007U, "ADRP: two pages: immlo = 2" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21, 0x90000007U, 20480, 1, 0xB0000027U, "ADRP: five pages: immlo = 1, immhi = 1" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21, 0x90000007U, -4096, 1, 0xF0FFFFE7U, "ADRP: minus one page: immlo = 3, immhi = 0x7FFFF" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21, 0x90000007U, (((int64_t)1 << 32) - 4096), 1, 0xF07FFFE7U, "ADRP: the largest forward offset 2^32 - 4096 is imm = 2^20 - 1" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21, 0x90000007U, -((int64_t)1 << 32), 1, 0x90800007U, "ADRP: the largest backward offset -2^32 is imm = -2^20" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21, 0x90000007U, ((int64_t)1 << 32), 0, 0, "ADRP: 2^32 is out of range" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21, 0x90000007U, 4097, 0, 0, "ADRP: an offset that is not whole pages" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21, 0x90000007U, 2048, 0, 0, "ADRP: half a page" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21, 0x90000007U, 6144, 0, 0, "ADRP: a page and a half" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21, 0x90000007U, -2048, 0, 0, "ADRP: minus half a page" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21_NC, 0x90000007U, ((int64_t)1 << 32), 1, 0x90800007U, "ADRP, no overflow check: 2^32 is imm = 2^20, bit 20 of the 21 bits: immhi = 0x40000" },
	{ ZC_R_AARCH64_ADR_GOT_PAGE, 0x90000007U, 4096, 1, 0xB0000007U, "ADRP of the GOT page: one page" },
	{ ZC_R_AARCH64_TLSGD_ADR_PAGE21, 0x90000007U, 8192, 1, 0xD0000007U, "ADRP of the general-dynamic entry: two pages" },
	{ ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21, 0x90000007U, -4096, 1, 0xF0FFFFE7U, "ADRP of the initial-exec slot: minus one page" },
	{ ZC_R_AARCH64_ADD_ABS_LO12_NC, 0x913FFC21U, 0x123456, 1, 0x91115821U, "ADD: the low 12 bits 0x456 are imm12" },
	{ ZC_R_AARCH64_ADD_ABS_LO12_NC, 0x91000021U, 0xFFF, 1, 0x913FFC21U, "ADD: 0xFFF" },
	{ ZC_R_AARCH64_ADD_ABS_LO12_NC, 0x91000021U, 0x1000, 1, 0x91000021U, "ADD: 0x1000 has no low bits" },
	{ ZC_R_AARCH64_TLSGD_ADD_LO12_NC, 0x91000000U, 0x2008, 1, 0x91002000U, "ADD of the general-dynamic entry: low 12 bits 8" },
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC, 0x91000000U, 0x30010, 1, 0x91004000U, "ADD, local-exec: low 12 bits 0x10" },
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12, 0x91400000U, 0x123456, 1, 0x91448C00U, "ADD with sh = 1, local-exec: the offset 0x123456 shifted right by 12 is 0x123" },
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12, 0x91400000U, 0xFFFFFF, 1, 0x917FFC00U, "ADD with sh = 1: the largest offset 2^24 - 1 is 0xFFF" },
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12, 0x91400000U, 0x1000000, 0, 0, "ADD with sh = 1: 2^24 is out of range" },
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12, 0x91400000U, -1, 0, 0, "ADD with sh = 1: a negative offset is out of range" },
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12, 0x91000000U, 0xFFF, 1, 0x913FFC00U, "ADD, local-exec with check: 0xFFF" },
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12, 0x91000000U, 0x1000, 0, 0, "ADD, local-exec with check: 0x1000 is out of range" },
	{ ZC_R_AARCH64_LDST8_ABS_LO12_NC, 0x39000000U, 0x1FFF, 1, 0x393FFC00U, "LDRB: byte offset 0xFFF is imm12 = 0xFFF" },
	{ ZC_R_AARCH64_LDST16_ABS_LO12_NC, 0x79000000U, 0x1FFE, 1, 0x791FFC00U, "LDRH: 0xFFE >> 1 = 0x7FF" },
	{ ZC_R_AARCH64_LDST16_ABS_LO12_NC, 0x79000000U, 0x1001, 0, 0, "LDRH: an odd address is misaligned" },
	{ ZC_R_AARCH64_LDST32_ABS_LO12_NC, 0xB9000000U, 0xFFC, 1, 0xB90FFC00U, "LDR 32-bit: 0xFFC >> 2 = 0x3FF" },
	{ ZC_R_AARCH64_LDST32_ABS_LO12_NC, 0xB9000000U, 0x1002, 0, 0, "LDR 32-bit: 0x002 is misaligned" },
	{ ZC_R_AARCH64_LDST64_ABS_LO12_NC, 0xF9000000U, 0x1008, 1, 0xF9000400U, "LDR 64-bit: 0x008 >> 3 = 1" },
	{ ZC_R_AARCH64_LDST64_ABS_LO12_NC, 0xF9000000U, 0xFF8, 1, 0xF907FC00U, "LDR 64-bit: 0xFF8 >> 3 = 0x1FF" },
	{ ZC_R_AARCH64_LDST64_ABS_LO12_NC, 0xF9000000U, 0x1004, 0, 0, "LDR 64-bit: 0x004 is misaligned" },
	{ ZC_R_AARCH64_LDST128_ABS_LO12_NC, 0x3D800000U, 0x2010, 1, 0x3D800400U, "LDR 128-bit: 0x010 >> 4 = 1" },
	{ ZC_R_AARCH64_LDST128_ABS_LO12_NC, 0x3D800000U, 0x2008, 0, 0, "LDR 128-bit: 0x008 is misaligned" },
	{ ZC_R_AARCH64_LD64_GOT_LO12_NC, 0xF9000000U, 0x3010, 1, 0xF9000800U, "LDR of a GOT entry: 0x010 >> 3 = 2" },
	{ ZC_R_AARCH64_LD64_GOT_LO12_NC, 0xF9000000U, 0x3004, 0, 0, "LDR of a GOT entry: misaligned" },
	{ ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC, 0xF9000000U, 0x5018, 1, 0xF9000C00U, "LDR of an initial-exec slot: 0x018 >> 3 = 3" },
	{ ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC, 0xF9000000U, 0x20, 1, 0xF9001000U, "LDR local-exec 64-bit: 0x20 >> 3 = 4" },
	{ ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC, 0xB9000000U, 0x24, 1, 0xB9002400U, "LDR local-exec 32-bit: 0x24 >> 2 = 9" },
	{ ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC, 0x79000000U, 0x6, 1, 0x79000C00U, "LDRH local-exec: 6 >> 1 = 3" },
	{ ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC, 0x39000000U, 0x7, 1, 0x39001C00U, "LDRB local-exec: 7" },
	{ ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12, 0xF9000000U, 0x1000, 0, 0, "LDR local-exec with check: 0x1000 is out of range" },
	{ ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12, 0xF9000000U, 0x20, 1, 0xF9001000U, "LDR local-exec with check: 0x20 >> 3 = 4" },
	{ ZC_R_AARCH64_LD_PREL_LO19, 0x58FFFFE1U, 8, 1, 0x58000041U, "LDR literal: 8 bytes is imm19 = 2 at bit 5, the register kept" },
	{ ZC_R_AARCH64_LD_PREL_LO19, 0x58FFFFE1U, -4, 1, 0x58FFFFE1U, "LDR literal: -4 bytes is imm19 = 0x7FFFF" },
	{ ZC_R_AARCH64_LD_PREL_LO19, 0x58000001U, 1048572, 1, 0x587FFFE1U, "LDR literal: the largest forward offset 2^20 - 4 is imm19 = 0x3FFFF" },
	{ ZC_R_AARCH64_LD_PREL_LO19, 0x58000001U, -1048576, 1, 0x58800001U, "LDR literal: the largest backward offset -2^20 is imm19 = 0x40000" },
	{ ZC_R_AARCH64_LD_PREL_LO19, 0x58000001U, 1048576, 0, 0, "LDR literal: 2^20 is out of range" },
	{ ZC_R_AARCH64_LD_PREL_LO19, 0x58000001U, -1048580, 0, 0, "LDR literal: -2^20 - 4 is out of range" },
	{ ZC_R_AARCH64_LD_PREL_LO19, 0x58000001U, 6, 0, 0, "LDR literal: a misaligned offset" },
	{ ZC_R_AARCH64_MOVW_UABS_G0, 0xD29FFFE3U, 0xF0, 1, 0xD2801E03U, "MOVZ: 0xF0 at bit 5 replaces the field, the register kept" },
	{ ZC_R_AARCH64_MOVW_UABS_G0, 0xD2800003U, 65535, 1, 0xD29FFFE3U, "MOVZ: the largest value 0xFFFF" },
	{ ZC_R_AARCH64_MOVW_UABS_G0, 0xD29FFFE3U, 0, 1, 0xD2800003U, "MOVZ: zero clears the field" },
	{ ZC_R_AARCH64_MOVW_UABS_G0, 0xD2800003U, 65536, 0, 0, "MOVZ: 2^16 is out of range" },
	{ ZC_R_AARCH64_MOVW_UABS_G0, 0xD2800003U, -1, 0, 0, "MOVZ: a negative value is out of range" },
	{ ZC_R_AARCH64_ABS64, 0xD503201FU, 0, 0, 0, "a data relocation is not an instruction field" },
	{ ZC_R_AARCH64_NONE, 0xD503201FU, 0, 0, 0, "no relocation is not a field either" },
	{ 4242, 0xD503201FU, 0, 0, 0, "an unknown type is refused" }
};

/*
 * The sentences the assembler must refuse, with the reason in the comment of each group.
 */
static const char *const rejected_texts[] = {
	/* Unknown mnemonics, and mnemonics of other architectures or outside the table. */
	"foo x0, x1", "mov", "movs x0, x1", "adds sp, x1, #1", "lsl", "ldr", "rev8 x0, x1",
	"b.zz 1f", "b.cond 1f", "bzz foo", "bnone foo", "bne", "bne foo, foo",

	/* Wrong operand counts and shapes. */
	"add x0, x1", "add x0", "add x0, x1, x2, x3", "ret x0, x1", "nop x0", "nop #0", "svc", "svc x0", "br", "br #1", "blr w0", "cbz x0", "cbz 1f",
	"ldr x0", "ldr x0, x1", "ldr x0, #4", "ldr [x0], x1", "str x0, [x1], x2", "stp x0, [sp]", "stp x0, x1", "ldp x0, x1, x2",
	"cset w0", "cset w0, w1", "cset w0, #1", "mrs x0", "mrs tpidr_el0, x0", "dmb", "fmov s0", "fcmp s0", "fcvt s0",

	/* Operand sizes that do not agree, and registers of the wrong kind. */
	"add w0, x1, #1", "add x0, w1, #1", "add x0, x1, w2", "mov x0, w1", "mov w0, x1", "mov x0, s1", "ldr x0, [w1]", "ldr w0, [x1, w2]",
	"ldr q0, [x1, w2, lsl #4]", "sxtb x0, x1", "sxtw w0, w1", "uxtb x0, w1", "uxtw x0, w1", "rev w0, x1", "fmov s0, x1", "fmov d0, w1",
	"fadd s0, d1, d2", "fadd s0, s1", "fcvtzs x0, x1", "fcvt s0, s1", "fcvt d0, d1", "fneg x0, x1", "cmp w0, x1", "tst x0, w1",
	"ldaxr x0, [x1, #8]", "ldar x0, [x1, x2]", "stlxr x0, x1, [x2]", "stlxr w0, [x1]", "ldp x0, w1, [sp]", "ldp s0, d1, [sp]", "mrs w0, tpidr_el0",

	/* The stack pointer and the zero register in places that take only the other. */
	"add xzr, x0, #1", "sub wzr, w0, #1", "orr sp, x0, x1", "and sp, x0, x1", "mov sp, xzr", "mov sp, #1", "add sp, xzr, #1", "cmp x1, sp",
	"mul sp, x0, x1", "lsl sp, x0, #1", "cbz sp, 1f", "br sp", "ldr sp, [x0]", "ldr x0, [xzr]", "ldr x0, [x1, sp]", "stp sp, x1, [x2]", "mrs sp, tpidr_el0",
	"add wsp, w0, wsp", "mov x0, wsp", "sxtb x0, wsp", "cset sp, eq",

	/*
	 * Upper case words are read only when all their letters are upper case, as GNU does; an upper case register before
	 * an operator stays a symbol; .set of a floating-point register name does not make it an integer (LLVM refuses it,
	 * GNU does not).
	 */
	"add Xzr, x0, x1", "mov x0, Sp", "mov x0, Lr", "csel x0, x1, x2, Eq", "add x0, x1, x2, Lsl #1", "add x0, x1, w2, Sxtw #2",
	"ldr x0, [x1, x2, Lsl #3]", "movi v0.4s, #1, Msl #8", "dmb Ish", "prfm PldL1Keep, [x0]", ".set D0, 8\n\tmov x0, D0",

	/* Immediates that do not fit. */
	"add x0, x1, #4097", "add x0, x1, #-4097", "add x0, x1, #-1, lsl #1", "add x0, x1, #-foo", "sub x0, x1, #0x1000000", "add x0, x1, #4096, lsl #12", "add x0, x1, #1, lsl #1", "add x0, x1, #1, lsl #24",
	"add x0, x1, #1, lsr #12", "add x0, x1, #1, asr #12", "cmp x0, #4097", "cmn x0, #-4097", "bic x0, x1, #0", "bic x0, x1, #-1", "bic w0, w1, #0xffffffff", "bic w0, w1, #0x100000000",
	"bics sp, x1, #1", "orn x0, x1, #5", "eon x0, x1, #foo", "and x0, x1, #0", "and x0, x1, #-1", "orr x0, x1, #5", "eor w0, w1, #0x100000000",
	"tst x0, #0x1234", "movz x0, #65536", "movz x0, #-1", "movk w0, #1, lsl #32", "movn x0, #1, lsl #64", "movz x0, #1, lsl #8", "movz x0, #1, lsl #17",
	"movz x0, #1, lsr #16", "mov x0, #0x123456", "mov x0, #0x1234567890", "mov w0, #0x100000000", "mov w0, #-0x80000001", "mov x0, #foo", "mov x0, #:lo12:foo",
	"lsl x0, x1, #64", "lsl w0, w1, #32", "lsr x0, x1, #-1", "asr w0, w1, #32", "lsl x0, x1, #foo", "add x0, x1, x2, lsl #64", "add w0, w1, w2, lsl #32", "add x0, x1, x2, ror #1",
	"neg x0, x1, ror #1", "svc #65536", "brk #-1", "brk #foo", "ldr x0, [x1, #32768]",
	"ldrb w0, [x1, #4096]", "ldur x0, [x1, #256]", "ldur x0, [x1, #-257]", "stur w0, [x1, #300]", "ldr x0, [x1, #256]!",
	"ldr x0, [x1, #-257]!", "ldr x0, [x1], #256", "ldr x0, [x2], #-257", "ldp x0, x1, [sp, #4]", "ldp x0, x1, [sp, #512]", "ldp x0, x1, [sp, #-520]", "ldp w0, w1, [sp, #256]",
	"stp q0, q1, [sp, #1024]", "stp q0, q1, [sp, #8]", "stp d0, d1, [sp, #-520]!", "ldp s0, s1, [sp], #256",

	/* Register offsets that are scaled wrongly. */
	"ldr x0, [x1, x2, lsl #2]", "ldr w0, [x1, x2, lsl #3]", "ldr q0, [x1, x2, lsl #3]", "ldrb w0, [x1, x2, lsl #1]", "ldrh w0, [x1, x2, lsl #2]", "ldrsw x0, [x1, x2, lsl #3]",
	"ldr x0, [x1, x2, lsr #3]", "ldr x0, [x1, x2, asr #3]", "ldr x0, [x1, x2, lsl]", "ldr x0, [x1, x2, lsl x3]", "ldr x0, [x1, x2, uxtw #3]",

	/* Extensions of the index that the width of the register does not take, and offsets no form holds. */
	"ldr x0, [x1, w2, lsl #3]", "ldr x0, [x1, x2, uxtw]", "ldr x0, [x1, x2, uxtx #3]", "ldr x0, [x1, w2, uxtb]", "ldr x0, [x1, wsp, uxtw]",
	"ldr x0, [x1, #257]", "ldr x0, [x1, #-257]", "ldr x0, [x1, w2, uxtw #2]", "ldrb w0, [x1, x2, sxtx #1]", "ldr x0, [x1, w2,]",

	/* Overlaps of registers the architecture leaves unpredictable. */
	"ldp x0, x0, [sp]", "ldp d1, d1, [sp]", "ldp x1, x2, [x1, #16]!", "ldp x1, x2, [x2], #16", "stp x1, x2, [x2, #16]!", "ldr x1, [x1, #8]!", "str w3, [x3], #4",
	"ldrb w1, [x1, #1]!", "stlxr w0, w0, [x1]", "stlxr w1, x2, [x1]", "stlxr w2, x2, [x3]", "stlxrb w1, w1, [x2]", "stlxrh w4, w3, [x4]",

	/* Modifiers on instructions that do not take them, and malformed modifiers. */
	"add x0, x1, :got:foo", "add x0, x1, :got_lo12:foo", "add x0, x1, :gottprel:foo", "add x0, x1, :gottprel_lo12:foo", "add x0, x1, :tlsgd:foo",
	"ldr x0, [x1, :got:foo]", "ldr w0, [x1, :got_lo12:foo]", "ldr q0, [x1, :got_lo12:foo]", "ldr x0, [x1, :tprel_hi12:foo]", "ldr q0, [x1, #:tprel_lo12_nc:foo]",
	"ldrsb x0, [x1, :got_lo12:foo]", "ldrsh x0, [x1, :got_lo12:foo]", "ldrsw x0, [x1, :got_lo12:foo]", "ldrsb x0, [x1, :gottprel_lo12:foo]",
	"ldrsh x0, [x1, #:gottprel_lo12:foo]", "ldrsw x0, [x1, :gottprel_lo12:foo]", "ldrsb w0, [x1, :got_lo12:foo]", "ldrsh w0, [x1, :gottprel_lo12:foo]",
	"ldrb w0, [x1, :got_lo12:foo]", "ldrh w0, [x1, :gottprel_lo12:foo]", "strb w0, [x1, :got_lo12:foo]", "strh w0, [x1, :gottprel_lo12:foo]",
	"str w0, [x1, :got_lo12:foo]",
	"ldr x0, [x1, :tlsgd_lo12:foo]", "ldr x0, [x1, :lo12:foo]!", "ldr x0, [x1], :lo12:foo", "ldur x0, [x1, :lo12:foo]", "ldp x0, x1, [sp, :lo12:foo]", "bl :lo12:foo", "b :got:foo",
	"b.eq :lo12:foo", "cbz x0, :lo12:foo", "adr x0, :got:foo", "adr x0, :lo12:foo", "adrp x0, :lo12:foo", "adrp x0, :tprel_hi12:foo", "adrp x0, :got_lo12:foo",
	"movz x0, #:lo12:foo", "svc #:lo12:foo", "and x0, x1, #:lo12:foo", "add x0, x1, :lo12:", "add x0, x1, :bad:foo", "add x0, x1, :lo12 foo", "add x0, x1, lo12:foo", "add x0, x1, ::foo",
	"add x0, x1, :lo12:foo@plt", "add x0, x1, #foo", "add x0, x1, foo", "ldr x0, [x1, foo]", "ldr x0, [x1, #foo]", "lsl x0, x1, #:lo12:foo", "add x0, x1, #1, lsl #12, lsl #12",
	"add x0, x1, #:tprel_lo12_nc:foo, lsl #12", "add x0, x1, #:lo12:foo, lsl #12", "add x0, x1, #:lo12:foo-bar",
	"add x0, x1, #:lo12:foo, lsl #1",

	/* Only an add takes a modifier in its immediate. */
	"adds x0, x1, :lo12:foo", "adds x0, x1, :tprel_lo12_nc:foo", "adds x0, x1, :tlsgd_lo12:foo",
	"adds w0, w1, #:lo12:foo", "adds w0, w1, :tprel_lo12_nc:foo", "adds w0, w1, :tlsgd_lo12:foo",
	"sub x0, x1, #:lo12:foo", "sub x0, x1, :tprel_lo12_nc:foo", "sub x0, x1, :tlsgd_lo12:foo",
	"sub w0, w1, :lo12:foo", "sub w0, w1, :tprel_lo12_nc:foo", "sub w0, w1, :tlsgd_lo12:foo",
	"subs x0, x1, #:lo12:foo", "subs x0, x1, :tprel_lo12_nc:foo", "subs x0, x1, :tlsgd_lo12:foo",
	"subs w0, w1, :lo12:foo", "subs w0, w1, :tprel_lo12_nc:foo", "subs w0, w1, :tlsgd_lo12:foo",
	"cmp x0, :lo12:foo", "cmp x0, #:lo12:foo", "cmp x0, :tprel_lo12_nc:foo", "cmp x0, :tlsgd_lo12:foo",
	"cmp w0, :lo12:foo", "cmp w0, :tprel_lo12_nc:foo", "cmp w0, :tlsgd_lo12:foo",
	"cmn x0, :lo12:foo", "cmn x0, :tprel_lo12_nc:foo", "cmn x0, :tlsgd_lo12:foo",
	"cmn w0, :lo12:foo", "cmn w0, :tprel_lo12_nc:foo", "cmn w0, :tlsgd_lo12:foo",

	/* The bit number of a test-and-branch outside its register, and a missing operand. */
	"tbz w0, #32, 1f", "tbz x0, #64, 1f", "tbnz x0, #-1, 1f", "tbz x0, #foo, 1f", "tbz x0, 1f",

	/* Targets that are plain numbers, and targets that cannot be reached by their type. */
	"b 8", "bl 0", "b.eq 4", "cbz x0, 4", "adr x0, 8", "adrp x0, 4096", "b #8",

	/* Syntax errors. */
	"add x0, x1,", "add x0 x1, x2", "add x0, , x2", "add , x0, x1", "add x0, x1, #", "ldr x0, [x1", "ldr x0, [x1, #8", "ldr x0, x1]", "ldr x0, [x1, #8]]", "ldr x0, [x1, x2",
	"ldr x0, []", "ldr x0, [, #8]", "ldr x0, [x1,]", "ldr x0, [#8]", "ldr x0, [x1] !", "ldr x0, [x1, x2]!", "ldr x0, [x1, x2], #8", "ldr x0, [x1], x2", "ldr x0, [x1, #8]!, #4",
	"ldr x0, [x1], #8!", "ldp x0, x1, [sp, x2]", "stp x0, x1, [sp], x2", "ret,", "ret x30,", "mov x0, x1,", "bl", "b.eq", "svc #", "svc #0 #1", "add x0, x1, x2 x3",
	"add x0, x1, #1 + ", "add x0, x1, x2, x3, x4, x5", "add x0, x1, :lo12_lo12_lo12_lo12_lo12_lo12_lo12_lo12:foo", "add x0, x1, :lo12:foo@got", "add x0, x1, #(1", "mov x0, #0x", "mov x0, #1e",
	"add ip2, sp, #16", "add x0, x31, #1", "add x0, x1, x32", "add w0, w1, w31", "ldr x0, [x31]", "mov v0, v1", "fadd v0, v1, v2", "fmov h0, h1", "fadd h0, h1, h2",
	"mov x0, x1 x2", "nop nop", "wfe wfe", "dmb ish ish", "dmb isb", "mrs x0, tpidr_el9",
	"fadd d0, d1, #1", "ldr d0, =1.0", "adr x0, foo, lsl #1", "clrex x0",

	/* The conditional, multiply, bitfield, extract, exclusive, prefetch, sign-extending and floating-point instructions with operands they do not take. */
	"csel x0, x1, w2, eq", "csel x0, x1, x2", "csel sp, x1, x2, eq", "csel x0, x1, x2, #1", "cinc x0, x1, al", "cinc x0, x1, x2, eq", "csetm x0, al",
	"cneg w0, x1, eq", "ccmp x0, #32, #0, eq", "ccmp x0, #-1, #0, eq", "ccmp x0, x1, #16, eq", "ccmn w0, x1, #0, eq", "ccmp x0, #1, eq",
	"ccmp sp, #1, #0, eq", "ccmp x0, #1, #0, #1", "madd x0, x1, x2", "madd x0, x1, w2, x3", "msub x1, x2, x3, sp", "smull x0, x1, x2",
	"smaddl x0, w1, w2, w3", "umulh w0, w1, w2", "mneg x0, x1, w2", "clz x0, w1", "rbit sp, x1", "rev32 w0, w1", "rev64 w0, w1", "cls w0, x1",
	"crc32x w0, w1, w2", "crc32b w0, w1, x2", "crc32cx x0, x1, x2", "ubfx x0, x1, #63, #2", "ubfx w0, w1, #32, #1", "ubfx x0, x1, #0, #0",
	"ubfx x0, x1, #0, #65", "sbfiz w0, w1, #4, #29", "bfi x0, x1, #-1, #1", "bfc x0, #64, #1", "ubfm x0, x1, #64, #0", "sbfm w0, w1, #0, #32",
	"bfxil x0, x1, #1", "ubfx x0, x1, #foo, #1", "extr x0, x1, x2, #64", "extr w0, w1, w2, #32", "extr x0, x1, w2, #1", "ror x0, x1, #64",
	"ror w0, w1, #32", "ror x0, x1, w2", "ldxr x0, [x1, #8]", "ldxr x0, [x1, x2]", "stxr w0, w0, [x1]", "stxr w1, x2, [x1]", "stxr x0, x1, [x2]",
	"stxp w1, x1, x2, [x3]", "stxp w2, x1, x2, [x3]", "stxp w3, x1, x2, [x3]", "ldxp x1, w2, [x3]", "stlxp x0, x1, x2, [x3]", "ldaxp x0, x1, [x2, #8]",
	"ldrsh x0, [x1, x2, lsl #2]", "ldrsb w0, [x1, x2, lsl #1]", "ldrsb w1, [x1, #1]!", "prfm #32, [x1]", "prfm pldl4keep, [x1]",
	"prfm pldl1keep, [x1, #4]", "prfm pldl1keep, [x1, #8]!", "prfm pldl1keep, [x1, :got_lo12:foo]", "prfum pldl1keep, [x1, #256]",
	"ldnp x0, x1, [x2, #8]!", "ldnp x0, x1, [x2, #4]", "ldpsw w0, w1, [x2]", "ldpsw x1, x2, [x1, #8]!", "ldursb x0, [x1, #256]", "fmadd s0, s1, s2, d3",
	"fmadd s0, s1, s2", "fsqrt s0, d1", "frintx q0, q1", "fmax s0, s1, d2", "fcsel s0, s1, s2", "fccmp s0, s1, #16, eq", "fccmp s0, d1, #0, eq",
	"fcmpe s0, d1",

	/* Constants that are no floating-point immediate, comparisons with anything but #0.0, and fraction bits outside the register. */
	"fmov d0, #33.0", "fmov d0, #0.1", "fmov d0, #0.0", "fmov d0, #0", "fmov d0, #32", "fmov d0, #-0.0", "fmov d0, #1.03125", "fmov d0, #0.0625",
	"fmov d0, #1.0x", "fmov d0, #1e400", "fmov d0, #:lo12:foo", "mov x0, #1.5", "fcmp d0, #-0.0", "fcmp d0, #0", "fcmp d0, #1.0", "fcmpe d0, #0",
	"scvtf d0, x1, #65", "scvtf s0, w1, #33", "ucvtf d0, x1, #0", "fcvtzs w0, d1, #33", "fcvtzu x0, d1, #-1", "scvtf d0, x1, #foo",

	/* Directives and sentences for the wrong target. */
	".arch armv9-a", ".arch armv8.2-a", ".arch armv7-a", ".arch", ".arch x86_64", ".arch armv8-a2", ".arch \"armv8-a\"", ".arch armv8-b",
	".arch armv8.1", ".arch armv8.1-a2", ".arch armv8.10-a", ".arch armv8.1-b",

	/* The atomic instructions of Armv8.1: names that are none of them, registers of the wrong width, and pairs that are none. */
	"stadda w1, [x3]", "staddal x1, [x3]", "caspb w0, w1, w2, w3, [x4]", "casph w0, w1, w2, w3, [x4]", "ldaddla x1, x2, [x3]",
	"ldaddbl x1, x2, [x3]", "ldaddb x1, x2, [x3]", "casah x1, x2, [x3]", "staddh x1, [x3]", "swp x1, w2, [x3]", "ldadd w1, x2, [x3]",
	"ldadd x1, x2, x3", "ldadd x1, [x3]", "stadd x1, x2, [x3]", "cas sp, x1, [x3]", "ldadd x1, x2, [x3, #8]", "stadd x1, [x3, #8]",
	"casp x1, x2, x4, x5, [x6]", "casp x0, x2, x4, x5, [x6]", "casp x0, x1, x3, x4, [x6]", "casp x0, x1, x2, x4, [x6]",
	"casp xzr, x0, x2, x3, [x6]", "casp w0, w1, x2, x3, [x6]", "casp x0, x1, [x6]", "ldadd d1, d2, [x3]",

	/* The unprivileged accesses, the literal loads and the instructions of the baseline that take only some operands. */
	"ldtr x0, [x1, #256]", "ldtr x0, [x1, #-257]", "ldtr x0, [x1, #8]!", "ldtr d0, [x1]", "ldtrb x0, [x1]", "ldtrsw w0, [x1]",
	"ldrsw w0, foo", "ldr b0, foo", "ldr h0, foo", "cinc x0, x1, nv", "udf", "udf x0", "udf #65536", "udf #-1", "hlt", "hlt #65536",
	"dcps1 #65536", "dcps1 x0", "drps x0", "ssbb #0", "pssbb #0", "dmb #16", "dmb #-1", "dsb #16", "isb #16", "clrex #16", "isb ish",
	"at s1e1r", "at zzz, x0", "at s1e1r, w0", "at civac, x0", "tlbi ivac",
	".inst foo", ".inst 0x100000000", ".inst -0x80000001", ".inst 1,", ".inst 1 2", ".inst #1", ".inst.n 1",
	".variant_pcs", ".variant_pcs foo, bar", ".variant_pcs 5",

	/* The integer vector instructions: arrangements a form does not take, mixed ones, other operand kinds, and second halves of the wrong width. */
	"shadd v0.2d, v1.2d, v2.2d", "add v0.4s, v1.4s, v2.2s", "add v0.4s, v1.4s, #1", "add v0.4s, v1.4s, x2", "add b0, b1, b2",
	"add v0.1d, v1.1d, v2.1d", "add v0.5s, v1.5s, v2.5s", "add v32.4s, v1.4s, v2.4s", "and v0.4s, v1.4s, v2.4s", "cmeq v0.4s, v1.4s, #1",
	"xtn v0.16b, v1.8h", "xtn2 v0.8b, v1.8h", "xtn2 b0, h1", "sqxtn2 h0, s1", "shll v0.8h, v1.8b, #7", "addv s0, v1.2s", "addp d0, v1.4s",
	"uaddl v0.8h, v1.16b, v2.16b", "uaddl2 v0.8h, v1.8b, v2.8b",
	"sqdmull v0.8h, v1.8b, v2.8b", "sqdmlal v0.8h, v1.8b, v2.8b", "pmull v0.4s, v1.4h, v2.4h",
	"mul v0.4h, v1.4h, v16.h[0]", "mul v0.4s, v1.4s, v2.s[4]", "mul v0.4s, v1.4s, v2.h[0]", "mul v0.8b, v1.8b, v2.b[0]",
	"fmla v0.2d, v1.2d, v2.d[2]", "sshr v0.8b, v1.8b, #0", "sshr v0.8b, v1.8b, #9", "shl v0.8b, v1.8b, #8", "shl v0.8b, v1.8b, #-1",
	"sshr s0, s1, #1", "mul v0.4h, v1.4h, v2.h[16]", "mul v0.4s, v1.4s, v2.s[1",

	/* The operations of dc, ic, tlbi and at without the register they need, and with one they do not take. */
	"dc civac", "dc cvac", "dc cvau", "dc zva", "dc ivac", "dc isw", "dc csw", "dc cisw", "ic ivau", "tlbi vae1is",
	"tlbi aside1is", "tlbi vaae1is", "tlbi vale1is", "tlbi vaale1is", "tlbi vae1", "tlbi aside1", "tlbi vaae1", "tlbi vale1",
	"tlbi vaale1", "tlbi ipas2e1is", "tlbi ipas2le1is", "tlbi vae2is", "tlbi vale2is", "tlbi ipas2e1", "tlbi ipas2le1",
	"tlbi vae2", "tlbi vale2", "tlbi vae3is", "tlbi vale3is", "tlbi vae3", "tlbi vale3", "at s1e1r", "at s1e1w", "at s1e0r",
	"at s1e0w", "at s1e2r", "at s1e2w", "at s12e1r", "at s12e1w", "at s12e0r", "at s12e0w", "at s1e3r", "at s1e3w",
	"ic iallu, x0", "ic ialluis, x0", "tlbi vmalle1is, x0", "tlbi vmalle1, x0", "tlbi alle2is, x0", "tlbi alle1is, x0",
	"tlbi vmalls12e1is, x0", "tlbi alle2, x0", "tlbi alle1, x0", "tlbi vmalls12e1, x0", "tlbi alle3is, x0", "tlbi alle3, x0",

	/* An integer with a prefix is no immediate of fmov, and only add takes the high part of a thread offset. */
	"fmov d0, #0x10", "fmov d0, #0x1", "fmov d0, #010", "fmov d0, #-0x2", "fmov d0, #0b10", "fmov s0, 0x2", "fmov d0, -010",
	"sub x0, x1, #:tprel_hi12:foo", "sub x0, x1, #:tprel_hi12:foo, lsl #12", "adds x0, x1, :tprel_hi12:foo", "subs x0, x1, #:tprel_hi12:foo",
	"cmp x0, #:tprel_hi12:foo", "cmn x0, #:tprel_hi12:foo",

	/* The instructions on lanes, the permutations and the tables: lanes and registers of the wrong width, and lists that are none. */
	"ext v0.16b, v1.16b, v2.16b, #16", "ext v0.4s, v1.4s, v2.4s, #1", "dup v0.4s, x1", "dup v0.2d, w1", "umov w0, v1.d[0]",
	"smov w0, v1.s[0]", "smov x0, v1.d[0]", "mov w0, v1.b[0]", "ins v0.b[16], w1", "ins v0.s[0], v1.h[0]", "fmov x0, v1.d[0]",
	"fmov v1.d[0], x0", "tbl v0.4s, { v1.16b }, v2.4s", "tbl v0.8b, { v1.8b }, v2.8b", "tbl v0.8b, { v1.16b, v3.16b }, v2.8b",
	"tbl v0.8b, { v1.16b, v2.16b, v3.16b, v4.16b, v5.16b }, v2.8b", "tbl v0.8b, { v1.16b-v5.16b }, v2.8b",
	"tbl v0.8b, { v1.16b-v2.8b }, v2.8b", "tbl v0.8b, { v1.16b, v2.16b, v2.8b", "tbl v0.8b, { }, v2.8b",
	"tbl v0.8b, { v1.16b - v2.16b, v3.16b }, v2.8b", "tbl v0.8b, { v1.b, v2.b }, v2.8b", "umov x0, v1.s[0]", "mov x0, v1.s[0]",
	"ins v0.s[4], w1", "dup v0.1d, x1", "dup v0.2d, v1.d[2]", "ext v0.8b, v1.8b, v2.8b, #8", "ext v0.8b, v1.8b, v2.8b, #-1",
	"fmov v1.d[1], w0", "dup v0.4s, wsp", "ins v0.d[0], v1.d[2]",

	/* The modified immediates: values, shifts and arrangements that no form takes. */
	"movi v0.16b, #256", "movi v0.4h, #1, lsl #16", "movi v0.4s, #1, lsl #7", "movi v0.4s, #1, msl #4", "movi v0.8h, #1, msl #8",
	"movi v0.2d, #1", "movi v0.16b, #1, lsl #8", "fmov v0.8h, x1", "fmov v0.4s, #0.1", "movi v0.8b, #-129",
	"movi v0.4s, #1, lsr #8", "movi v0.2s, #1, msl #24", "movi v0.2d, #0x1ff", "fmov v0.2d, #0x1", "orr v0.8b, #1",
	"bic v0.2s, #1, msl #8", "mvni v0.8b, #1", "movi d0, #1, lsl #8", "movi v0.4h, #1, msl #8", "fmov v0.1d, #1.0",
	"fmov v0.4s, #0.0",

	/* The loads and stores of structures: addresses, post-indexes, lists and lanes that no form takes. */
	"ld1 { v0.16b }, [x0, #16]", "ld1 { v0.16b }, [x0], #8", "ld1 { v0.16b }, [x0], xzr", "ld1 { v0.16b }, [x0], w1",
	"ld1 { v0.16b }, [x0, #16]!", "ld1 { v0.16b, v2.16b }, [x0]", "ld1 { v0.16b, v1.8b }, [x0]", "ld2 { v0.16b }, [x0]",
	"ld2 { v0.1d, v1.1d }, [x0]", "ld3 { v0.s, v1.s, v2.s }[4], [x0]", "ld1r { v0.4s }, [x0], #16", "ld1 v0.16b, [x0]",
	"ld1 { v0.16b, [x0]", "ld1 { }, [x0]", "ldr x0, [x1], x2", "ld1 { v0.b }[16], [x0]", "ld1 { v0.d }[2], [x0]",
	"ld1 { v0.b, v1.h }[0], [x0]", "ld1 { v0.b, v1.b }, [x0]", "ld4r { v0.8b, v1.8b, v2.8b, v3.8b }, [x0], #16",
	"ld1 { v0.8b }, [x0], #16", "st1 { v0.16b }, [x0, :lo12:foo]", "ld1 { v0.16b }, [x0], sp", "ld1 { v0.16b }, [w0]",
	"ld1r { v0.b }[0], [x0]", "st1 { v0.1s }, [x0]", "ld1 { v0.16b }, [x0], #x1", "ld1 { v0.8b }, [x0], #x1",
	"ld2 { v0.8b-v2.8b }, [x0]", "ld1 { v0.b }[0], [x0], #2", "ld1r { v0.8b }", "ld1 { v0.s }[0], [x0, #4]", "ldr x0, [x1], xzr",

	/* The loads and stores of structures take no written offset, not even 0, before a post-index or without one. */
	"ld1 { v0.16b }, [x0, #0]", "st4 { v0.4s, v1.4s, v2.4s, v3.4s }, [x0, #0]", "ld1r { v0.4s }, [x0, #0]",
	"ld2 { v0.s, v1.s }[1], [sp, #0]", "ld1 { v0.16b }, [x0, 0]", "ld1 { v0.16b }, [x0, #0], #16",
	"ld3 { v0.8b, v1.8b, v2.8b }, [x0, #0], x2", "st1 { v0.d }[0], [x0, #8], #8",

	/* A post-index follows a bare base register: an offset inside the brackets is refused, not dropped. */
	"ldr x0, [x1, #8], #16", "ldr x0, [x1, #0], #16", "str x0, [x1, #8], #16", "ldp x0, x1, [x2, #16], #32",
	"stp x0, x1, [x2, #16], #32", "ldpsw x0, x1, [x2, #8], #16", "ldrsb w0, [x1, #1], #2", "ldrsh w0, [x1, #2], #4",
	"strh w0, [x1, #2], #4", "ldr x0, [x1, x2], #16", "ldr x0, [x1, #8]!, #16",

	/* A range of registers does not begin and end at the same one. */
	"tbl v0.8b, { v1.16b-v1.16b }, v2.8b", "ld1 { v0.16b-v0.16b }, [x0]", "ld1 { v31.b-v31.b }[0], [x0]",

	/* The floating-point vector instructions: arrangements, immediates and registers that no form takes. */
	"fadd v0.8b, v1.8b, v2.8b", "fcvtl v0.4s, v1.8h", "fcvtn v0.8h, v1.4s", "fcvtxn v0.4h, v1.4s", "scvtf v0.4s, v1.4s, #33",
	"fcmgt v0.2s, v1.2s, #1.0", "fcmgt v0.2s, v1.2s, #-0.0", "fabs v0.2s, v1.4s", "fcvtn v0.2s, v1.2s", "fcvtl v0.2d, v1.4s",
	"faddp s0, v1.4s", "fmaxv s0, v1.2s", "fmaxv d0, v1.2d", "scvtf v0.2s, v1.2s, #0", "fcvtxn v0.2s, v1.2s", "fcvtxn d0, s1",
	"fcmle v0.2s, v1.2s, #1", "fadd v0.4h, v1.4h, v2.4h", "frecpx v0.2s, v1.2s", "urecpe v0.2d, v1.2d", "scvtf d0, s1",
	"fcvtzs d0, d1, #65", "fmaxnmv s0, v1.2s"
};

static void open_diagnostic_stream(void);
static int assemble_text(const char *text, struct zc_obj *obj, struct zc_diag *diag);
static const struct zc_obj_section *text_section(const struct zc_obj *obj);
static uint32_t word_at(const struct zc_obj_section *section, size_t index);
static void check_vector(const struct a64_vector *vector);
static void run_vectors(const struct a64_vector *vectors, unsigned count);
static void check_reloc_vector(const struct a64_reloc_vector *vector);
static void check_rejected(const char *text);
static void check_program(const char *text, const uint32_t *expected, unsigned count, unsigned reloc_count);
static struct a64_asm_operand make_register(cg_reg reg, unsigned size);
static struct a64_asm_operand make_immediate(int64_t value);
static struct a64_asm_operand make_target(int64_t offset);
static struct a64_asm_operand make_memory(cg_reg base, unsigned mode, int64_t offset);
static int encode_operands(const char *mnemonic, unsigned count, const struct a64_asm_operand *operands, struct a64_encoded *out, const char **message);
static void check_encoded(const char *what, const char *mnemonic, unsigned count, const struct a64_asm_operand *operands, uint32_t expected);
static void check_refused(const char *what, const char *mnemonic, unsigned count, const struct a64_asm_operand *operands);
static void check_assembled_word(const char *text, uint32_t expected);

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
 * Assembles a text with the arm64 operation table: 0, or -1 when the assembler reported an error.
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
	zc_diag_init(diag, "test_a64_enc", diagnostic_stream);
	zc_obj_init(obj, &zc_target_arm64);

	/* Assembles the text. */
	status = as_assemble_ops("test.s", text, strlen(text), &zc_target_arm64, &a64_as_target_ops, obj, diag);

	/* Reports whether the assembly succeeded. */
	return status;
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
 * Returns the instruction word at a word index of a section, read least significant byte first.
 */
static uint32_t
word_at(
	const struct zc_obj_section *section,
	size_t index)
{
	const unsigned char *bytes;

	/* The four bytes of the word, the first being the lowest. */
	bytes = (const unsigned char *)section->data.data + index * 4;
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/*
 * Checks one vector: the text assembles to the word and leaves no relocation.
 *
 * The text is assembled between two numeric labels, so that 1f is the next instruction and 1b is the instruction itself.
 */
static void
check_vector(
	const struct a64_vector *vector)
{
	char text[TEXT_SIZE];
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	int status;

	/* The text must assemble without an error. */
	sprintf(text, "1: %s\n1:\n", vector->text);
	status = assemble_text(text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		sprintf(check_message, "[%.300s] did not assemble", vector->text);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}

	/* One word, the expected one. */
	section = text_section(&obj);
	check_count++;
	if (section->data.length != 4) {
		sprintf(check_message, "[%.300s] assembled to %lu bytes, expected 4", vector->text, (unsigned long)section->data.length);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}
	check_count++;
	if (word_at(section, 0) != vector->word) {
		sprintf(check_message, "[%.300s] assembled to 0x%08lX, expected 0x%08lX (%.300s)", vector->text, (unsigned long)word_at(section, 0), (unsigned long)vector->word, vector->derivation);
		check_fail(__FILE__, __LINE__, check_message);
	}

	/* No relocation: the labels of the text resolve inside the object. */
	check_count++;
	if (section->relocs.count != 0) {
		sprintf(check_message, "[%.300s] left %lu relocations, expected none", vector->text, (unsigned long)section->relocs.count);
		check_fail(__FILE__, __LINE__, check_message);
	}
	zc_obj_free(&obj);
}

/*
 * Checks every vector of a table.
 */
static void
run_vectors(
	const struct a64_vector *vectors,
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
 * Checks one vector with a relocation: the word, and the type, place, addend and symbol of the relocation.
 */
static void
check_reloc_vector(
	const struct a64_reloc_vector *vector)
{
	char text[TEXT_SIZE];
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	int different;
	int status;

	/* The text must assemble without an error. */
	sprintf(text, "%s\n", vector->text);
	status = assemble_text(text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		sprintf(check_message, "[%.300s] did not assemble", vector->text);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}

	/* One word with the field of the symbol left clear. */
	section = text_section(&obj);
	check_count++;
	if (section->data.length != 4 || word_at(section, 0) != vector->word) {
		sprintf(check_message, "[%.300s] assembled to %lu bytes starting 0x%08lX, expected 0x%08lX (%.300s)", vector->text, (unsigned long)section->data.length, (unsigned long)word_at(section, 0), (unsigned long)vector->word, vector->derivation);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}

	/* One relocation of the expected type, place and addend. */
	check_count++;
	if (section->relocs.count != 1) {
		sprintf(check_message, "[%.300s] left %lu relocations, expected 1", vector->text, (unsigned long)section->relocs.count);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}
	reloc = zc_vec_at(&section->relocs, 0);
	check_count++;
	if (reloc->type != vector->type || reloc->offset != 0 || reloc->addend != vector->addend) {
		sprintf(check_message, "[%.300s] relocation is type %u at %lu addend %ld, expected type %u at 0 addend %ld", vector->text, (unsigned)reloc->type, (unsigned long)reloc->offset, (long)reloc->addend, (unsigned)vector->type, (long)vector->addend);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}

	/* The symbol it is against. */
	symbol = zc_obj_symbol_at(&obj, reloc->symbol);
	check_count++;
	different = strcmp(symbol->name, vector->symbol);
	if (different != 0) {
		sprintf(check_message, "[%.300s] relocation is against '%s', expected '%s'", vector->text, symbol->name, vector->symbol);
		check_fail(__FILE__, __LINE__, check_message);
	}
	zc_obj_free(&obj);
}

/*
 * Checks that a text is refused with at least one error.
 */
static void
check_rejected(
	const char *text)
{
	char full[TEXT_SIZE];
	struct zc_obj obj;
	struct zc_diag diag;
	int status;

	/* Assembles the text between the two labels, which must fail and say so. */
	sprintf(full, "1: %s\n1:\n", text);
	status = assemble_text(full, &obj, &diag);
	check_count++;
	if (status == 0 || diag.error_count == 0) {
		sprintf(check_message, "[%.300s] was accepted", text);
		check_fail(__FILE__, __LINE__, check_message);
	}
	zc_obj_free(&obj);
}

/*
 * Checks that a text of several instructions assembles to the words and leaves that many relocations.
 */
static void
check_program(
	const char *text,
	const uint32_t *expected,
	unsigned count,
	unsigned reloc_count)
{
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	unsigned index;
	int status;

	/* The program must assemble without an error. */
	status = assemble_text(text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		sprintf(check_message, "[%.300s] did not assemble", text);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}

	/* The size, each word and the number of relocations. */
	section = text_section(&obj);
	check_count++;
	if (section->data.length != (size_t)count * 4) {
		sprintf(check_message, "[%.100s...] assembled to %lu bytes, expected %u", text, (unsigned long)section->data.length, count * 4);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}
	for (index = 0;
	     index < count;
	     index++) {
		check_count++;
		if (word_at(section, index) != expected[index]) {
			sprintf(check_message, "[%.100s...] word %u is 0x%08lX, expected 0x%08lX", text, index, (unsigned long)word_at(section, index), (unsigned long)expected[index]);
			check_fail(__FILE__, __LINE__, check_message);
		}
	}
	check_count++;
	if (section->relocs.count != reloc_count) {
		sprintf(check_message, "[%.100s...] left %lu relocations, expected %u", text, (unsigned long)section->relocs.count, reloc_count);
		check_fail(__FILE__, __LINE__, check_message);
	}
	zc_obj_free(&obj);
}

/*
 * Builds a register operand of a size in bytes.
 */
static struct a64_asm_operand
make_register(
	cg_reg reg,
	unsigned size)
{
	struct a64_asm_operand operand;

	/* A general register, or a floating-point one when the id is a V register. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = A64_OPD_REG;
	operand.reg = reg;
	operand.size = size;
	if (reg >= A64_V0 && reg <= A64_V31)
		operand.is_fp = 1;
	return operand;
}

/*
 * Builds an immediate operand with a constant.
 */
static struct a64_asm_operand
make_immediate(
	int64_t value)
{
	struct a64_asm_operand operand;

	/* A constant, with no symbol and no modifier. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = A64_OPD_IMM;
	operand.expr.is_constant = 1;
	operand.expr.value = value;
	return operand;
}

/*
 * Builds a target operand holding the byte offset from the instruction.
 */
static struct a64_asm_operand
make_target(
	int64_t offset)
{
	struct a64_asm_operand operand;

	/* A plain number: the offset the instruction is to encode. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = A64_OPD_TARGET;
	operand.expr.is_constant = 1;
	operand.expr.value = offset;
	return operand;
}

/*
 * Builds a memory operand of a base register, an addressing mode and a constant offset.
 */
static struct a64_asm_operand
make_memory(
	cg_reg base,
	unsigned mode,
	int64_t offset)
{
	struct a64_asm_operand operand;

	/* The base and the offset; a register offset is set by the caller. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = A64_OPD_MEM;
	operand.reg = base;
	operand.mem_mode = mode;
	operand.expr.is_constant = 1;
	operand.expr.value = offset;
	return operand;
}

/*
 * Encodes an instruction built by hand: 0, or -1 with the message of the refusal.
 */
static int
encode_operands(
	const char *mnemonic,
	unsigned count,
	const struct a64_asm_operand *operands,
	struct a64_encoded *out,
	const char **message)
{
	struct a64_asm_inst inst;
	unsigned index;

	/* The instruction as the assembler's parser would hand it over. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = mnemonic;
	inst.operand_count = count;
	for (index = 0;
	     index < count;
	     index++)
		inst.op[index] = operands[index];

	/* Encodes it. */
	return a64_encode(&inst, out, message);
}

/*
 * Checks that an instruction built by hand encodes to a word with no fixup.
 */
static void
check_encoded(
	const char *what,
	const char *mnemonic,
	unsigned count,
	const struct a64_asm_operand *operands,
	uint32_t expected)
{
	struct a64_encoded out;
	const char *message;
	int status;

	/* The instruction must be accepted. */
	status = encode_operands(mnemonic, count, operands, &out, &message);
	check_count++;
	if (status != 0) {
		sprintf(check_message, "[%.200s] was refused: %s", what, message);
		check_fail(__FILE__, __LINE__, check_message);
		return;
	}

	/* The word is the expected one and no fixup is left. */
	check_count++;
	if (out.word != expected || out.fixup_count != 0) {
		sprintf(check_message, "[%.200s] encoded to 0x%08lX with %u fixups, expected 0x%08lX and none", what, (unsigned long)out.word, out.fixup_count, (unsigned long)expected);
		check_fail(__FILE__, __LINE__, check_message);
	}
}

/*
 * Checks that an instruction built by hand is refused with a message.
 */
static void
check_refused(
	const char *what,
	const char *mnemonic,
	unsigned count,
	const struct a64_asm_operand *operands)
{
	struct a64_encoded out;
	const char *message;
	int status;

	/* The instruction must be refused, and say why. */
	message = NULL;
	status = encode_operands(mnemonic, count, operands, &out, &message);
	check_count++;
	if (status == 0 || message == NULL) {
		sprintf(check_message, "[%.200s] was accepted", what);
		check_fail(__FILE__, __LINE__, check_message);
	}
}

/*
 * Checks that one text assembles to one word with no relocation.
 */
static void
check_assembled_word(
	const char *text,
	uint32_t expected)
{
	struct a64_vector vector;

	/* A vector of one row. */
	vector.text = text;
	vector.word = expected;
	vector.derivation = "worked out by hand";
	check_vector(&vector);
}

/*
 * Checks the instructions of the C runtime: the worked examples, and the start sequence assembled as one program.
 */
static void
test_a64_enc_crt_instructions(void)
{
	/*
	 * The start sequence of the runtime, with its numeric label: each word as the diagrams give it
	 * (see the rows of the table for the formulas), the three calls leaving a CALL26 relocation each,
	 * and "b 1b" a branch back one word, imm26 = -1.
	 */
	static const char start_text[] =
		"\tmov x29, xzr\n\tmov x30, xzr\n\tmov x19, sp\n\tldr x20, [x19]\n\tadd x21, x19, #8\n"
		"\tadd x22, x21, x20, lsl #3\n\tadd x22, x22, #8\n\tmov x0, x20\n\tmov x1, x21\n\tmov x2, x22\n"
		"\tbl __libc_init\n\tmov x0, x20\n\tmov x1, x21\n\tmov x2, x22\n\tbl main\n\tbl exit\n"
		"1:\n\twfe\n\tb 1b\n";
	static const uint32_t start_words[] = {
		0xAA1F03FDU, 0xAA1F03FEU, 0x910003F3U, 0xF9400274U, 0x91002275U, 0x8B140EB6U, 0x910022D6U,
		0xAA1403E0U, 0xAA1503E1U, 0xAA1603E2U, 0x94000000U, 0xAA1403E0U, 0xAA1503E1U, 0xAA1603E2U,
		0x94000000U, 0x94000000U, 0xD503205FU, 0x17FFFFFFU
	};

	/* Every row of the table. */
	run_vectors(crt_vectors, sizeof(crt_vectors) / sizeof(crt_vectors[0]));

	/* The start sequence as one program. */
	check_program(start_text, start_words, sizeof(start_words) / sizeof(start_words[0]), 3);
}

/*
 * Checks all 31 registers in each position, the stack pointer and the zero register, and where each is refused.
 */
static void
test_a64_enc_registers(void)
{
	static const char *const refused[] = {
		"add xzr, x0, #1", "add wzr, w0, #1", "orr sp, x0, x1", "orr wsp, w0, w1", "mov sp, xzr", "add sp, xzr, #1", "cmp x1, sp",
		"and sp, x0, x1", "mul sp, x0, x1", "ldr x0, [xzr]", "ldr x0, [x1, sp]", "cbz sp, 1f", "br sp", "mov x0, w1", "add w0, x1, #1",
		"add x31, x0, #1", "mov v0, v1", "ldr x0, [w1]", "add ip2, sp, #16"
	};
	char text[TEXT_SIZE];
	struct a64_asm_operand operands[3];
	unsigned number;
	unsigned index;

	/* The register-only rows of the table: logical and shifted instructions, mul, sdiv and udiv. */
	run_vectors(logreg_vectors, sizeof(logreg_vectors) / sizeof(logreg_vectors[0]));

	/* Every register number in the destination, first and second source of a shifted add, as 64-bit and 32-bit registers. */
	for (number = 0;
	     number < 31;
	     number++) {
		sprintf(text, "add x%u, x1, x2", number);
		check_assembled_word(text, 0x8B000000U | (2U << 16) | (1U << 5) | number);
		sprintf(text, "add x1, x%u, x2", number);
		check_assembled_word(text, 0x8B000000U | (2U << 16) | (number << 5) | 1U);
		sprintf(text, "add x1, x2, x%u", number);
		check_assembled_word(text, 0x8B000000U | (number << 16) | (2U << 5) | 1U);
		sprintf(text, "add w%u, w1, w2", number);
		check_assembled_word(text, 0x0B000000U | (2U << 16) | (1U << 5) | number);
		sprintf(text, "sub w1, w%u, w2", number);
		check_assembled_word(text, 0x4B000000U | (2U << 16) | (number << 5) | 1U);
		sprintf(text, "mov x%u, sp", number);
		check_assembled_word(text, 0x91000000U | (31U << 5) | number);
		sprintf(text, "mov sp, x%u", number);
		check_assembled_word(text, 0x91000000U | (number << 5) | 31U);
	}

	/* The floating-point registers V0 to V31 in each of the three sizes. */
	for (number = 0;
	     number < 32;
	     number++) {
		sprintf(text, "fadd d%u, d1, d2", number);
		check_assembled_word(text, 0x1E602800U | (2U << 16) | (1U << 5) | number);
		sprintf(text, "fsub s1, s%u, s2", number);
		check_assembled_word(text, 0x1E203800U | (2U << 16) | (number << 5) | 1U);
		sprintf(text, "ldr q%u, [sp]", number);
		check_assembled_word(text, 0x3DC00000U | (31U << 5) | number);
	}

	/* Register number 31 is the stack pointer where the diagram names Rn or Rd of an immediate add, and the zero register elsewhere. */
	check_assembled_word("add sp, sp, #16", 0x91000000U | (16U << 10) | (31U << 5) | 31U);
	check_assembled_word("add wsp, wsp, #16", 0x11000000U | (16U << 10) | (31U << 5) | 31U);
	check_assembled_word("add x0, sp, #16", 0x91000000U | (16U << 10) | (31U << 5));
	check_assembled_word("orr x0, xzr, x1", 0xAA000000U | (1U << 16) | (31U << 5));
	check_assembled_word("add x0, xzr, x1", 0x8B000000U | (1U << 16) | (31U << 5));
	check_assembled_word("add x0, x1, xzr", 0x8B000000U | (31U << 16) | (1U << 5));
	check_assembled_word("add wzr, w1, w2", 0x0B000000U | (2U << 16) | (1U << 5) | 31U);
	check_assembled_word("ldr xzr, [sp]", 0xF9400000U | (31U << 5) | 31U);
	check_assembled_word("str wzr, [x1]", 0xB9000000U | (1U << 5) | 31U);
	check_assembled_word("mov lr, xzr", 0xAA000000U | (31U << 16) | (31U << 5) | 30U);

	/* The same through the encoder with registers built by id: sp and zr both encode as 31. */
	operands[0] = make_register(A64_SP, 8);
	operands[1] = make_register(A64_SP, 8);
	operands[2] = make_immediate(16);
	check_encoded("add sp, sp, #16 by id", "add", 3, operands, 0x910043FFU);
	operands[0] = make_register(A64_XZR, 8);
	operands[1] = make_register(A64_XZR, 8);
	operands[2] = make_register(A64_X1, 8);
	check_encoded("add xzr, xzr, x1 by id", "add", 3, operands, 0x8B0103FFU);
	operands[0] = make_register(A64_X0, 8);
	operands[1] = make_register(A64_SP, 8);
	operands[2] = make_immediate(0);
	check_refused("add x0, sp, #0 with the second register of a shifted add", "orr", 3, operands);

	/* The stack pointer and the zero register where the other is needed, and names that are not registers. */
	for (index = 0;
	     index < sizeof(refused) / sizeof(refused[0]);
	     index++)
		check_rejected(refused[index]);
}

/*
 * Checks the immediate of add, sub, cmp and cmn at the boundaries of the 12-bit field and its shift.
 */
static void
test_a64_enc_add_sub_imm(void)
{
	static const char *const refused[] = {
		"add x0, x1, #4097", "sub x0, x1, #0x1000000", "add x0, x1, #-0x1000000", "add x0, x1, #-4097", "add x0, x1, #4096, lsl #12", "add x0, x1, #1, lsl #1",
		"add x0, x1, #1, lsl #24", "add x0, x1, #1, lsr #12", "cmp x0, #4097", "cmn x0, #-4097", "add x0, x1, #0xfff001", "sub w0, w1, #0x1001000",
		"add x0, x1, #1, lsl #12, lsl #12", "cmp x0, #1, asr #12"
	};
	char text[TEXT_SIZE];
	unsigned immediate;
	unsigned index;

	/* Every row of the table. */
	run_vectors(addsub_vectors, sizeof(addsub_vectors) / sizeof(addsub_vectors[0]));

	/* Every 12-bit immediate, plain and with the shift flag, in add and in cmp. */
	for (immediate = 0;
	     immediate < 4096;
	     immediate++) {
		sprintf(text, "add x3, x4, #%u", immediate);
		check_assembled_word(text, 0x91000000U | (immediate << 10) | (4U << 5) | 3U);
		sprintf(text, "sub w3, w4, #%u, lsl #12", immediate);
		check_assembled_word(text, 0x51400000U | (immediate << 10) | (4U << 5) | 3U);
		sprintf(text, "cmp x4, #%u", immediate);
		check_assembled_word(text, 0xF1000000U | (immediate << 10) | (4U << 5) | 31U);
		if (immediate != 0) {
			sprintf(text, "add x3, x4, #0x%x", immediate << 12);
			check_assembled_word(text, 0x91400000U | (immediate << 10) | (4U << 5) | 3U);

			/* A negative immediate is the opposite instruction of its magnitude. */
			sprintf(text, "add x3, x4, #-%u", immediate);
			check_assembled_word(text, 0xD1000000U | (immediate << 10) | (4U << 5) | 3U);
			sprintf(text, "cmn w4, #-0x%x", immediate << 12);
			check_assembled_word(text, 0x71400000U | (immediate << 10) | (4U << 5) | 31U);
		}
	}

	/* The values with no form. */
	for (index = 0;
	     index < sizeof(refused) / sizeof(refused[0]);
	     index++)
		check_rejected(refused[index]);
}

/*
 * Checks the logical immediates: the table of runs of ones, every shape of the element, and the values with none.
 */
static void
test_a64_enc_logical_imm(void)
{
	static const char *const refused[] = {
		"and x0, x1, #0", "and x0, x1, #-1", "orr x0, x1, #5", "eor w0, w1, #0x100000000", "tst x0, #0x1234", "and w0, w1, #0xffffffff",
		"and w0, w1, #-1", "orr x0, x1, #0x8000000000000002", "and x0, x1, #foo", "and x0, x1, #1.5", "orr w0, w1, #0x5555555500000001"
	};
	char text[TEXT_SIZE];
	const struct logical_case *entry;
	uint32_t word;
	unsigned index;

	/* Every row of the table. */
	run_vectors(logimm_vectors, sizeof(logimm_vectors) / sizeof(logimm_vectors[0]));

	/* Each case of the table of runs, as AND of a 64-bit or a 32-bit register. */
	for (index = 0;
	     index < sizeof(logical_cases) / sizeof(logical_cases[0]);
	     index++) {
		entry = &logical_cases[index];
		if (entry->width == 64) {
			sprintf(text, "and x1, x2, #0x%lx", (unsigned long)entry->value);
			word = 0x92000000U | (entry->n << 22) | (entry->immr << 16) | (entry->imms << 10) | (2U << 5) | 1U;
		} else {
			sprintf(text, "and w1, w2, #0x%lx", (unsigned long)(entry->value & 0xFFFFFFFFUL));
			word = 0x12000000U | (entry->n << 22) | (entry->immr << 16) | (entry->imms << 10) | (2U << 5) | 1U;
		}
		check_assembled_word(text, word);
	}

	/* The values with no form. */
	for (index = 0;
	     index < sizeof(refused) / sizeof(refused[0]);
	     index++)
		check_rejected(refused[index]);
}

/*
 * Checks the aliases of mov for an immediate: movz, movn and the bitmask orr in that order, and the registers.
 */
static void
test_a64_enc_mov_aliases(void)
{
	static const char *const refused[] = {
		"mov x0, #0x123456", "mov x0, #0x1234567890", "mov w0, #0x100000000", "mov w0, #-0x80000001", "mov x0, #foo", "mov x0, #:lo12:foo",
		"mov x0, w1", "mov w0, x1", "mov sp, #1", "mov x0, #0x1234567812345678", "mov w0, #0x12345678", "mov s0, #1", "mov x0, #1.5", "mov sp, xzr"
	};
	unsigned index;

	/* Every row of the table, including the register aliases of the mov rows. */
	run_vectors(movimm_vectors, sizeof(movimm_vectors) / sizeof(movimm_vectors[0]));

	/* The wide immediate with a chunk in each of the four places, in each of the three instructions. */
	check_assembled_word("mov x0, #0xabcd", 0xD2800000U | (0xABCDU << 5));
	check_assembled_word("mov x0, #0xabcd0000", 0xD2800000U | (1U << 21) | (0xABCDU << 5));
	check_assembled_word("mov x0, #0xabcd00000000", 0xD2800000U | (2U << 21) | (0xABCDU << 5));
	check_assembled_word("mov x0, #0xabcd000000000000", 0xD2800000U | (3U << 21) | (0xABCDU << 5));
	check_assembled_word("mov x0, #0xffffffffffff5432", 0x92800000U | (0xABCDU << 5));
	check_assembled_word("mov x0, #0xffffffff5432ffff", 0x92800000U | (1U << 21) | (0xABCDU << 5));
	check_assembled_word("mov x0, #0xffff5432ffffffff", 0x92800000U | (2U << 21) | (0xABCDU << 5));
	check_assembled_word("mov x0, #0x5432ffffffffffff", 0x92800000U | (3U << 21) | (0xABCDU << 5));

	/* The values that are not one instruction. */
	for (index = 0;
	     index < sizeof(refused) / sizeof(refused[0]);
	     index++)
		check_rejected(refused[index]);
}

/*
 * Checks the shifts by an immediate and by a register, the extends, the byte reversals and cset.
 */
static void
test_a64_enc_shifts_extends(void)
{
	static const char *const refused[] = {
		"lsl x0, x1, #64", "lsl w0, w1, #32", "lsr x0, x1, #-1", "asr w0, w1, #32", "lsl x0, x1, #foo", "sxtb x0, x1", "sxtw w0, w1", "uxtb x0, w1",
		"uxtw x0, w1", "rev w0, x1", "rev16 x0, w1", "cset w0, w1", "cset w0, al", "cset w0, nv", "cset w0, #1", "lsl x0, w1, #1",
		"asr x0, x1, x2, x3", "lsl x0, x1, w2", "ror x0, x1, #64",
		"add x0, x1, w2", "add x0, x1, w2, uxtw #5", "add x0, x1, w2, uxtx", "add x0, x1, x2, uxtw", "add x0, sp, w1, lsl #2", "add x0, xzr, w2, uxtw",
		"add w0, w1, x2, uxtx", "cmp x1, w2", "cmp x1, w2, lsl #5", "adds sp, x0, #1", "subs sp, x0, x1", "ands sp, x0, #1", "adds x0, x1, x2, ror #1",
		"negs x0, x1, ror #1", "adcs x0, x1, x2, lsl #1", "adc x0, x1, #1", "ngc x0, sp", "bic x0, x1, sp", "orn w0, w1, x2", "add x0, x1, x2, uxtw #2 #3"
	};
	char text[TEXT_SIZE];
	unsigned amount;
	unsigned index;

	/* Every row of the table. */
	run_vectors(shift_vectors, sizeof(shift_vectors) / sizeof(shift_vectors[0]));

	/* Every shift amount of a 64-bit and a 32-bit register: lsl is immr = -n mod size and imms = size - 1 - n, lsr and asr are immr = n and imms = size - 1. */
	for (amount = 0;
	     amount < 64;
	     amount++) {
		sprintf(text, "lsl x1, x2, #%u", amount);
		check_assembled_word(text, 0xD3400000U | (((64U - amount) % 64U) << 16) | ((63U - amount) << 10) | (2U << 5) | 1U);
		sprintf(text, "lsr x1, x2, #%u", amount);
		check_assembled_word(text, 0xD3400000U | (amount << 16) | (63U << 10) | (2U << 5) | 1U);
		sprintf(text, "asr x1, x2, #%u", amount);
		check_assembled_word(text, 0x93400000U | (amount << 16) | (63U << 10) | (2U << 5) | 1U);
		if (amount < 32) {
			sprintf(text, "lsl w1, w2, #%u", amount);
			check_assembled_word(text, 0x53000000U | (((32U - amount) % 32U) << 16) | ((31U - amount) << 10) | (2U << 5) | 1U);
			sprintf(text, "lsr w1, w2, #%u", amount);
			check_assembled_word(text, 0x53000000U | (amount << 16) | (31U << 10) | (2U << 5) | 1U);
			sprintf(text, "asr w1, w2, #%u", amount);
			check_assembled_word(text, 0x13000000U | (amount << 16) | (31U << 10) | (2U << 5) | 1U);
		}
	}

	/* The forms that are refused. */
	for (index = 0;
	     index < sizeof(refused) / sizeof(refused[0]);
	     index++)
		check_rejected(refused[index]);
}

/*
 * Checks the loads and stores: every size and addressing mode, the offsets at their limits, and the refusals.
 */
static void
test_a64_enc_load_store(void)
{
	static const char *const refused[] = {
		"ldr x0, [x1, #32768]", "ldrb w0, [x1, #4096]",
		"ldur x0, [x1, #256]", "ldur x0, [x1, #-257]", "stur w0, [x1, #300]", "ldr x0, [x1, #256]!", "ldr x0, [x1, #-257]!",
		"ldr x0, [x1], #256", "ldr x0, [x2], #-257", "ldp x0, x1, [sp, #4]", "ldp x0, x1, [sp, #512]", "ldp x0, x1, [sp, #-520]", "ldp w0, w1, [sp, #256]",
		"stp q0, q1, [sp, #1024]", "stp q0, q1, [sp, #8]", "stp d0, d1, [sp, #-520]!", "ldp s0, s1, [sp], #256", "ldr x0, [x1, x2, lsl #2]",
		"ldr w0, [x1, x2, lsl #3]", "ldr q0, [x1, x2, lsl #3]", "ldrb w0, [x1, x2, lsl #1]", "ldrh w0, [x1, x2, lsl #2]", "ldrsw x0, [x1, x2, lsl #3]",
		"ldr x0, [x1, x2, lsr #3]", "ldr x0, [x1, x2, lsl]", "ldr x0, [x1, x2, uxtw #3]", "ldp x0, x0, [sp]", "ldp d1, d1, [sp]", "ldp x1, x2, [x1, #16]!",
		"ldp x1, x2, [x2], #16", "stp x1, x2, [x2, #16]!", "ldr x1, [x1, #8]!", "str w3, [x3], #4", "ldrb w1, [x1, #1]!", "ldaxr x0, [x1, #8]",
		"ldar x0, [x1, x2]", "ldr x0, [x1", "ldr x0, [x1, #8", "ldr x0, [x1, x2], #8", "ldr x0, [x1, x2]!", "ldr x0, [x1, #8]!, #4", "ldr x0, [x1] !"
	};
	char text[TEXT_SIZE];
	unsigned offset;
	unsigned index;

	/* Every row of the table. */
	run_vectors(ldst_vectors, sizeof(ldst_vectors) / sizeof(ldst_vectors[0]));

	/* Every multiple of 8 that fits the unsigned offset of a 64-bit load, and every multiple of 16 of a 128-bit store. */
	for (offset = 0;
	     offset < 4096;
	     offset++) {
		sprintf(text, "ldr x1, [x2, #%u]", offset * 8);
		check_assembled_word(text, 0xF9400000U | (offset << 10) | (2U << 5) | 1U);
		sprintf(text, "str q1, [x2, #%u]", offset * 16);
		check_assembled_word(text, 0x3D800000U | (offset << 10) | (2U << 5) | 1U);
		if ((offset % 17) == 0) {
			sprintf(text, "ldrh w1, [x2, #%u]", offset * 2);
			check_assembled_word(text, 0x79400000U | (offset << 10) | (2U << 5) | 1U);
			sprintf(text, "ldr s1, [x2, #%u]", offset * 4);
			check_assembled_word(text, 0xBD400000U | (offset << 10) | (2U << 5) | 1U);
		}
	}

	/* Every signed 9-bit offset of the unscaled, pre-index and post-index forms. */
	for (offset = 0;
	     offset < 512;
	     offset++) {
		sprintf(text, "ldur x1, [x2, #%d]", (int)offset - 256);
		check_assembled_word(text, 0xF8400000U | (((offset + 256) & 0x1FF) << 12) | (2U << 5) | 1U);
		sprintf(text, "str w1, [x2, #%d]!", (int)offset - 256);
		check_assembled_word(text, 0xB8000C00U | (((offset + 256) & 0x1FF) << 12) | (2U << 5) | 1U);
		sprintf(text, "ldr d1, [x2], #%d", (int)offset - 256);
		check_assembled_word(text, 0xFC400400U | (((offset + 256) & 0x1FF) << 12) | (2U << 5) | 1U);
	}

	/* The accesses that are refused. */
	for (index = 0;
	     index < sizeof(refused) / sizeof(refused[0]);
	     index++)
		check_rejected(refused[index]);
}

/*
 * Checks the branches: targets as labels (before and after), as byte offsets built by hand, and at the limits of each field.
 */
static void
test_a64_enc_branches(void)
{
	static const char forward_text[] = "\tb 2f\n\tnop\n2:\tret\n";
	static const uint32_t forward_words[] = { 0x14000002U, 0xD503201FU, 0xD65F03C0U };
	static const char backward_text[] = "1:\tnop\n\tnop\n\tnop\n\tb.eq 1b\n\tcbnz x3, 1b\n\tbl 1b\n";
	static const uint32_t backward_words[] = {
		0xD503201FU, 0xD503201FU, 0xD503201FU,
		0x54000000U | (0x7FFFDU << 5),		/* B.cond EQ, -12 bytes: imm19 = -3 */
		0xB5000000U | (0x7FFFCU << 5) | 3U,	/* CBNZ x3, -16 bytes: imm19 = -4 */
		0x94000000U | 0x3FFFFFBU		/* BL, -20 bytes: imm26 = -5 */
	};
	static const char address_text[] = "\tadr x0, 2f\n\tnop\n2:\tadr x1, 2b\n\tadr x2, 2f\n2:\n";
	static const uint32_t address_words[] = {
		0x10000000U | (2U << 5),		/* ADR x0, +8: immlo = 0, immhi = 2 */
		0xD503201FU,
		0x10000000U | 1U,			/* ADR x1, 2b: the label is this instruction, offset 0 */
		0x10000000U | (1U << 5) | 2U		/* ADR x2, +4 */
	};
	static const struct {
		const char *mnemonic;
		unsigned register_size;		/* the size of the register that precedes the target, 0 when there is none */
		int64_t offset;
		int ok;
		uint32_t word;
		const char *derivation;
	} cases[] = {
		{ "b", 0, 8, 1, 0x14000002U, "B: 8 bytes is imm26 = 2" },
		{ "b", 0, -4, 1, 0x17FFFFFFU, "B: -4 bytes is imm26 = 0x3FFFFFF" },
		{ "b", 0, 134217724, 1, 0x15FFFFFFU, "B: 2^27 - 4" },
		{ "b", 0, -134217728, 1, 0x16000000U, "B: -2^27" },
		{ "b", 0, 134217728, 0, 0, "B: 2^27 is out of range" },
		{ "b", 0, -134217732, 0, 0, "B: -2^27 - 4 is out of range" },
		{ "b", 0, 2, 0, 0, "B: a misaligned offset" },
		{ "bl", 0, 12, 1, 0x94000003U, "BL: 12 bytes is imm26 = 3" },
		{ "b.eq", 0, 8, 1, 0x54000040U, "B.cond EQ: imm19 = 2" },
		{ "b.le", 0, -4, 1, 0x54FFFFEDU, "B.cond LE (1101): imm19 = 0x7FFFF" },
		{ "b.ne", 0, 1048572, 1, 0x547FFFE1U, "B.cond NE: 2^20 - 4" },
		{ "b.ne", 0, -1048576, 1, 0x54800001U, "B.cond NE: -2^20" },
		{ "b.ne", 0, 1048576, 0, 0, "B.cond: 2^20 is out of range" },
		{ "cbz", 8, 4, 1, 0xB4000023U, "CBZ x3: imm19 = 1" },
		{ "cbnz", 4, -1048576, 1, 0x35800003U, "CBNZ w3: -2^20" },
		{ "cbnz", 4, 1048576, 0, 0, "CBNZ: 2^20 is out of range" }
	};
	struct a64_asm_operand operands[2];
	unsigned index;
	unsigned count;

	/* Every row of the table. */
	run_vectors(branch_vectors, sizeof(branch_vectors) / sizeof(branch_vectors[0]));

	/* Branches to labels before and after the instruction resolve inside the object. */
	check_program(forward_text, forward_words, 3, 0);
	check_program(backward_text, backward_words, 6, 0);
	check_program(address_text, address_words, 4, 0);

	/* A conditional branch beyond +-1 MiB cannot be encoded: the assembler refuses it and does not leave it to the linker. */
	check_rejected("b.eq 2f\n\t.skip 1048576\n2:\tnop");
	check_rejected("cbz x0, 2f\n\t.skip 1048576\n2:\tnop");

	/* The offset of a test-and-branch is 14 bits of words, +-32 KiB. */
	check_rejected("tbz x0, #0, 2f\n\t.skip 32768\n2:\tnop");

	/* Offsets built by hand, at the limits of each field, with the encoder alone. */
	for (index = 0;
	     index < sizeof(cases) / sizeof(cases[0]);
	     index++) {
		count = 1;
		operands[0] = make_target(cases[index].offset);
		if (cases[index].register_size != 0) {
			operands[0] = make_register(A64_X3, cases[index].register_size);
			operands[1] = make_target(cases[index].offset);
			count = 2;
		}
		if (cases[index].ok)
			check_encoded(cases[index].derivation, cases[index].mnemonic, count, operands, cases[index].word);
		else
			check_refused(cases[index].derivation, cases[index].mnemonic, count, operands);
	}

	/* ADR takes any byte offset within 2^20, ADRP whole pages within 2^32. */
	operands[0] = make_register(A64_X5, 8);
	operands[1] = make_target(5);
	check_encoded("adr x5, +5", "adr", 2, operands, 0x10000000U | (1U << 29) | (1U << 5) | 5U);
	operands[1] = make_target(1048575);
	check_encoded("adr x5, 2^20 - 1", "adr", 2, operands, 0x10000000U | (3U << 29) | (0x3FFFFU << 5) | 5U);
	operands[1] = make_target(1048576);
	check_refused("adr x5, 2^20", "adr", 2, operands);
	operands[1] = make_target(4096);
	check_encoded("adrp x5, +4096", "adrp", 2, operands, 0x90000000U | (1U << 29) | 5U);
	operands[1] = make_target(-4096);
	check_encoded("adrp x5, -4096", "adrp", 2, operands, 0x90000000U | (3U << 29) | (0x7FFFFU << 5) | 5U);
	operands[1] = make_target(4097);
	check_refused("adrp x5, +4097", "adrp", 2, operands);
	operands[1] = make_target((int64_t)1 << 32);
	check_refused("adrp x5, +2^32", "adrp", 2, operands);
}

/*
 * Checks the scalar floating-point forms and the refusals of sizes that do not agree.
 */
static void
test_a64_enc_fp(void)
{
	static const char *const refused[] = {
		"fmov s0", "fmov s0, x1", "fmov d0, w1", "fmov x0, s1", "fmov w0, d1", "fmov h0, h1", "fadd s0, d1, d2", "fadd s0, s1", "fadd v0, v1, v2",
		"fcmp s0", "fcmp s0, d1", "fcvt s0, s1", "fcvt d0, d1", "fcvtzs x0, x1", "fcvtzu w0, w1",
		"fneg x0, x1", "fmov q0, q1", "fadd q0, q1, q2", "fabs s0, d1", "fsqrt d0, x1", "fcsel d0, d1, s2, eq"
	};
	unsigned number;
	char text[TEXT_SIZE];
	unsigned index;

	/* Every row of the table. */
	run_vectors(fp_vectors, sizeof(fp_vectors) / sizeof(fp_vectors[0]));

	/* The type field is single (00) or double (01): every register number in a conversion of each size. */
	for (number = 0;
	     number < 32;
	     number++) {
		sprintf(text, "scvtf s%u, x1", number);
		check_assembled_word(text, 0x9E220000U | (1U << 5) | number);
		sprintf(text, "fcvtzu x1, d%u", number);
		check_assembled_word(text, 0x9E790000U | (number << 5) | 1U);
		sprintf(text, "fcmp d%u, d31", number);
		check_assembled_word(text, 0x1E602000U | (31U << 16) | (number << 5));
	}

	/* The forms that are refused. */
	for (index = 0;
	     index < sizeof(refused) / sizeof(refused[0]);
	     index++)
		check_rejected(refused[index]);
}

/*
 * Checks svc, brk, the hints, mrs, msr (register and immediate), the barriers, dc, ic, tlbi and eret.
 */
static void
test_a64_enc_system(void)
{
	static const char *const refused[] = {
		"svc #65536", "svc #-1", "svc", "svc x0", "brk #-1", "brk #foo", "brk", "wfe #1", "nop #0", "mrs x0", "mrs w0, tpidr_el0",
		"mrs x0, tpidr_el9", "mrs tpidr_el0, x0", "dmb", "dmb isb", "dmb Ish", "dmb ish, sy",
		"clrex x0",
		"mrs x0, s1_0_c0_c0_0", "mrs x0, s3_8_c0_c0_0", "mrs x0, s3_0_c16_c0_0", "msr cntvct_el0, w0", "mrs w0, cntvct_el0",
		"dsb", "yield x0", "hint #128", "hint x0", "hint", "wfi x0", "sev #1",
		"dc zzz, x0", "ic civac, x0", "dc civac", "dc civac, w0", "ic ivau, sp", "dc ivau, x0", "dc x0, x1", "msr tpidr_el0, #1", "msr x0, x1",
		"bti x0", "bti k", "bti c, j", "bti #34", "psb", "psb x0", "tsb c", "paciasp x0", "csdb #1", "mrs x0, midr_el9", "eret x0", "tlbi x0", "tlbi zzz", "tlbi vae1, w0",
		"msr daifset, #16", "msr daifset, #-1", "msr daifset, x0", "mrs x0, daifset", "msr daifclr, #foo",
		"smc #65536", "smc x0", "smc", "hvc #-1", "hvc x0", "msr dbgbcr16_el1, x0", "msr dbgbcr01_el1, x0", "msr dbgxcr0_el1, x0",
		"msr dbgbc0_el1, x0", "msr dbgbcr0_el2, x0", "msr dbgbcr0_el1x, x0", "mrs x0, dbgbvr"
	};
	char text[TEXT_SIZE];
	unsigned immediate;
	unsigned index;

	/* Every row of the table. */
	run_vectors(system_vectors, sizeof(system_vectors) / sizeof(system_vectors[0]));

	/* Every option of dmb that has a name is CRm, and every 16-bit immediate of svc and brk is bits 20:5. */
	for (immediate = 0;
	     immediate < 65536;
	     immediate += 257) {
		sprintf(text, "svc #%u", immediate);
		check_assembled_word(text, 0xD4000001U | (immediate << 5));
		sprintf(text, "brk #%u", immediate);
		check_assembled_word(text, 0xD4200000U | (immediate << 5));
	}
	check_assembled_word("svc #65535", 0xD4000001U | (65535U << 5));

	/* The forms that are refused. */
	for (index = 0;
	     index < sizeof(refused) / sizeof(refused[0]);
	     index++)
		check_rejected(refused[index]);
}

/*
 * One instruction with a symbol operand, built by hand: what the encoder must record as its fixup.
 */
struct symbol_case {
	const char *mnemonic;
	unsigned leading;		/* how many registers come before the symbol */
	unsigned register_size;		/* their size in bytes */
	enum a64_operand_kind kind;	/* the operand that holds the symbol */
	unsigned modifier;		/* its modifier number */
	unsigned shift;			/* the amount of an "lsl" operand after it, 0 when none */
	uint32_t type;			/* the relocation expected */
	int pc_relative;
};

/*
 * The symbol forms.  Modifier numbers: 2 lo12, 3 got, 4 got_lo12, 5 tprel_hi12, 6 tprel_lo12_nc, 7 gottprel, 8 gottprel_lo12, 9 tlsgd, 10 tlsgd_lo12.
 */
static const struct symbol_case symbol_cases[] = {
	{ "b", 0, 0, A64_OPD_TARGET, 0, 0, ZC_R_AARCH64_JUMP26, 1 },
	{ "bl", 0, 0, A64_OPD_TARGET, 0, 0, ZC_R_AARCH64_CALL26, 1 },
	{ "b.eq", 0, 0, A64_OPD_TARGET, 0, 0, ZC_R_AARCH64_CONDBR19, 1 },
	{ "cbz", 1, 8, A64_OPD_TARGET, 0, 0, ZC_R_AARCH64_CONDBR19, 1 },
	{ "cbnz", 1, 4, A64_OPD_TARGET, 0, 0, ZC_R_AARCH64_CONDBR19, 1 },
	{ "adr", 1, 8, A64_OPD_TARGET, 0, 0, ZC_R_AARCH64_ADR_PREL_LO21, 1 },
	{ "adrp", 1, 8, A64_OPD_TARGET, 0, 0, ZC_R_AARCH64_ADR_PREL_PG_HI21, 1 },
	{ "adrp", 1, 8, A64_OPD_TARGET, 3, 0, ZC_R_AARCH64_ADR_GOT_PAGE, 1 },
	{ "adrp", 1, 8, A64_OPD_TARGET, 7, 0, ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21, 1 },
	{ "adrp", 1, 8, A64_OPD_TARGET, 9, 0, ZC_R_AARCH64_TLSGD_ADR_PAGE21, 1 },
	{ "add", 2, 8, A64_OPD_IMM, 2, 0, ZC_R_AARCH64_ADD_ABS_LO12_NC, 0 },
	{ "add", 2, 8, A64_OPD_IMM, 5, 12, ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12, 0 },
	{ "add", 2, 8, A64_OPD_IMM, 6, 0, ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC, 0 },
	{ "add", 2, 8, A64_OPD_IMM, 10, 0, ZC_R_AARCH64_TLSGD_ADD_LO12_NC, 0 },
	{ "ldr", 1, 8, A64_OPD_MEM, 2, 0, ZC_R_AARCH64_LDST64_ABS_LO12_NC, 0 },
	{ "ldr", 1, 8, A64_OPD_MEM, 4, 0, ZC_R_AARCH64_LD64_GOT_LO12_NC, 0 },
	{ "ldr", 1, 8, A64_OPD_MEM, 8, 0, ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC, 0 },
	{ "ldr", 1, 8, A64_OPD_MEM, 6, 0, ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC, 0 }
};

static struct a64_asm_operand make_symbol(enum a64_operand_kind kind, unsigned modifier);

/*
 * Builds an operand of a kind that names a symbol, with a modifier.
 */
static struct a64_asm_operand
make_symbol(
	enum a64_operand_kind kind,
	unsigned modifier)
{
	struct a64_asm_operand operand;

	/* The symbol is the assembler's symbol number 1; a memory operand has a base register and the symbol as its offset. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = kind;
	operand.reg = A64_X2;
	operand.mem_mode = A64_MEM_OFFSET;
	operand.expr.symbol = 1;
	operand.expr.modifier = modifier;
	return operand;
}

/*
 * Checks the relocation of each symbol form, which field it leaves clear, and how data words are written and relocated.
 */
static void
test_a64_enc_fixups(void)
{
	static const char *const refused[] = {
		"add x0, x1, :got:foo", "add x0, x1, :got_lo12:foo", "add x0, x1, :gottprel:foo", "add x0, x1, :tlsgd:foo", "ldr x0, [x1, :got:foo]",
		"ldr w0, [x1, :got_lo12:foo]", "ldr q0, [x1, :got_lo12:foo]", "ldr x0, [x1, :tprel_hi12:foo]", "ldr x0, [x1, :tlsgd_lo12:foo]", "ldr x0, [x1, :lo12:foo]!",
		"ldr x0, [x1], :lo12:foo", "ldur x0, [x1, :lo12:foo]", "ldp x0, x1, [sp, :lo12:foo]", "bl :lo12:foo", "b :got:foo", "b.eq :lo12:foo", "cbz x0, :lo12:foo",
		"adr x0, :got:foo", "adrp x0, :lo12:foo", "adrp x0, :tprel_hi12:foo", "movz x0, #:lo12:foo", "svc #:lo12:foo", "and x0, x1, #:lo12:foo", "add x0, x1, :lo12:",
		"add x0, x1, :bad:foo", "add x0, x1, :lo12 foo", "add x0, x1, ::foo", "add x0, x1, #foo", "add x0, x1, foo", "ldr x0, [x1, #foo]",
		"add x0, x1, #:tprel_lo12_nc:foo, lsl #12", "add x0, x1, #:lo12:foo, lsl #12", "add x0, x1, #:lo12:foo-bar",
		"b 8", "bl 0", "b.eq 4", "cbz x0, 4", "adr x0, 8", "adrp x0, 4096", "add x0, x1, :lo12:foo@plt"
	};
	static const uint32_t local_words[] = { 0x14000002U, 0xD503201FU, 0xD503201FU };
	static const char absolute_text[] = "\t.word foo\n\t.hword foo\n\t.quad foo+8\n\t.word foo-.\n\t.hword foo-.\n\t.quad foo-.\n";
	static const struct {
		uint32_t type;
		uint64_t offset;
		int64_t addend;
	} data_relocs[] = {
		{ ZC_R_AARCH64_ABS32, 0, 0 },
		{ ZC_R_AARCH64_ABS16, 4, 0 },
		{ ZC_R_AARCH64_ABS64, 6, 8 },
		{ ZC_R_AARCH64_PREL32, 14, 0 },
		{ ZC_R_AARCH64_PREL16, 18, 0 },
		{ ZC_R_AARCH64_PREL64, 20, 0 }
	};
	char text[TEXT_SIZE];
	struct a64_asm_operand operands[4];
	struct a64_encoded encoded;
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const char *message;
	unsigned count;
	unsigned index;
	int status;

	/* Every instruction that leaves a relocation: the word with its field clear and the relocation's type, place, addend and symbol. */
	for (index = 0;
	     index < sizeof(reloc_vectors) / sizeof(reloc_vectors[0]);
	     index++)
		check_reloc_vector(&reloc_vectors[index]);

	/* The encoder alone: a symbol operand leaves a fixup, with the flags of whether it counts from the instruction. */
	memset(operands, 0, sizeof(operands));
	operands[0] = make_register(A64_X1, 8);
	operands[1] = make_register(A64_X1, 8);
	operands[2] = make_immediate(0);
	operands[2].expr.is_constant = 0;
	operands[2].expr.symbol = 1;
	operands[2].expr.modifier = 2;
	status = encode_operands("add", 3, operands, &encoded, &message);
	CHECK(status == 0 && encoded.fixup_count == 1 && encoded.fixup.reloc_type == ZC_R_AARCH64_ADD_ABS_LO12_NC && encoded.fixup.pc_relative == 0);
	operands[0] = make_register(A64_X1, 8);
	memset(&operands[1], 0, sizeof(operands[1]));
	operands[1].kind = A64_OPD_TARGET;
	operands[1].expr.symbol = 1;
	status = encode_operands("adrp", 2, operands, &encoded, &message);
	CHECK(status == 0 && encoded.fixup_count == 1 && encoded.fixup.reloc_type == ZC_R_AARCH64_ADR_PREL_PG_HI21 && encoded.fixup.pc_relative == 1);
	status = encode_operands("bl", 1, &operands[1], &encoded, &message);
	CHECK(status == 0 && encoded.fixup_count == 1 && encoded.fixup.reloc_type == ZC_R_AARCH64_CALL26 && encoded.fixup.pc_relative == 1 && encoded.word == 0x94000000U);
	status = encode_operands("b", 1, &operands[1], &encoded, &message);
	CHECK(status == 0 && encoded.fixup.reloc_type == ZC_R_AARCH64_JUMP26);
	operands[0] = make_register(A64_X1, 8);
	operands[1] = make_register(A64_X1, 8);
	operands[2] = make_immediate(7);
	status = encode_operands("add", 3, operands, &encoded, &message);
	CHECK(status == 0 && encoded.fixup_count == 0 && encoded.word == 0x91001C21U);

	/* Every symbol form through the encoder alone: the relocation it names, and whether it counts from the instruction. */
	for (index = 0;
	     index < sizeof(symbol_cases) / sizeof(symbol_cases[0]);
	     index++) {
		count = 0;
		while (count < symbol_cases[index].leading) {
			operands[count] = make_register(A64_X1, symbol_cases[index].register_size);
			count++;
		}
		operands[count] = make_symbol(symbol_cases[index].kind, symbol_cases[index].modifier);
		count++;
		if (symbol_cases[index].shift != 0) {
			operands[count] = make_immediate(0);
			operands[count].kind = A64_OPD_SHIFT;
			operands[count].shift_amount = symbol_cases[index].shift;
			count++;
		}
		status = encode_operands(symbol_cases[index].mnemonic, count, operands, &encoded, &message);
		check_count++;
		if (status != 0 || encoded.fixup_count != 1 || encoded.fixup.reloc_type != symbol_cases[index].type || encoded.fixup.pc_relative != symbol_cases[index].pc_relative) {
			sprintf(check_message, "[%s with a symbol] gives status %d, %u fixups, type %u, pc-relative %d; expected type %u, pc-relative %d (%s)", symbol_cases[index].mnemonic, status, encoded.fixup_count,
				(unsigned)encoded.fixup.reloc_type, encoded.fixup.pc_relative, (unsigned)symbol_cases[index].type, symbol_cases[index].pc_relative, status != 0 ? message : "ok");
			check_fail(__FILE__, __LINE__, check_message);
		}
	}

	/* A local label of the same text resolves inside the object, a local page address stays a relocation against the section. */
	check_program("\tb 2f\n\tnop\n2:\tnop\n", local_words, 3, 0);
	check_program("\t.inst 0x14000002, 0xD503201F, 0xD503201F\n\t.inst\n", local_words, 3, 0);
	status = assemble_text("\tadrp x0, 2f\n\tnop\n2:\tnop\n", &obj, &diag);
	check_count++;
	section = text_section(&obj);
	if (status != 0 || section->relocs.count != 1) {
		check_fail(__FILE__, __LINE__, "adrp to a local label stays a relocation");
	} else {
		reloc = zc_vec_at(&section->relocs, 0);
		check_count++;
		if (reloc->type != ZC_R_AARCH64_ADR_PREL_PG_HI21 || reloc->addend != 8)
			check_fail(__FILE__, __LINE__, "adrp to a local label is ADR_PREL_PG_HI21 with the label's offset as the addend");
	}
	zc_obj_free(&obj);

	/* The data words that name a symbol leave the relocations of their size, absolute and relative. */
	status = assemble_text(absolute_text, &obj, &diag);
	check_count++;
	section = text_section(&obj);
	if (status != 0 || section->relocs.count != 6) {
		check_fail(__FILE__, __LINE__, "the six data directives leave six relocations");
	} else {
		for (index = 0;
		     index < 6;
		     index++) {
			reloc = zc_vec_at(&section->relocs, index);
			check_count++;
			if (reloc->type != data_relocs[index].type || reloc->offset != data_relocs[index].offset || reloc->addend != data_relocs[index].addend) {
				sprintf(text, "data relocation %u is type %u at %lu addend %ld", index, (unsigned)reloc->type, (unsigned long)reloc->offset, (long)reloc->addend);
				check_fail(__FILE__, __LINE__, text);
			}
		}
	}
	zc_obj_free(&obj);

	/* The instructions that cannot take the modifier written. */
	for (index = 0;
	     index < sizeof(refused) / sizeof(refused[0]);
	     index++)
		check_rejected(refused[index]);
}

/*
 * One call of the assembler's fixup writer: a relocation type, the size of the field, a value and what is expected.
 */
struct fixup_case {
	uint32_t type;
	unsigned size;
	int64_t value;
	uint32_t before;		/* the first word of the field before, for an instruction type */
	int status;			/* 0 written, 1 left as a relocation, -1 refused */
	uint64_t after;			/* the field after a write, as a number read least significant byte first */
	const char *derivation;
};

/*
 * The data types at the limits of their ranges (the absolute ones hold a signed or an unsigned number, the relative ones a signed one), and the instruction types.
 */
static const struct fixup_case fixup_cases[] = {
	{ ZC_R_AARCH64_ABS16, 2, 65535, 0, 0, 0xFFFF, "ABS16: the largest unsigned value" },
	{ ZC_R_AARCH64_ABS16, 2, -32768, 0, 0, 0x8000, "ABS16: the smallest signed value" },
	{ ZC_R_AARCH64_ABS16, 2, 65536, 0, -1, 0, "ABS16: one past the unsigned range" },
	{ ZC_R_AARCH64_ABS16, 2, -32769, 0, -1, 0, "ABS16: one before the signed range" },
	{ ZC_R_AARCH64_ABS16, 4, 1, 0, -1, 0, "ABS16 in a field of 4 bytes" },
	{ ZC_R_AARCH64_ABS32, 4, (((int64_t)1 << 32) - 1), 0, 0, 0xFFFFFFFFU, "ABS32: the largest unsigned value" },
	{ ZC_R_AARCH64_ABS32, 4, -((int64_t)1 << 31), 0, 0, 0x80000000U, "ABS32: the smallest signed value" },
	{ ZC_R_AARCH64_ABS32, 4, ((int64_t)1 << 32), 0, -1, 0, "ABS32: one past the unsigned range" },
	{ ZC_R_AARCH64_ABS32, 4, (-((int64_t)1 << 31) - 1), 0, -1, 0, "ABS32: one before the signed range" },
	{ ZC_R_AARCH64_ABS32, 8, 1, 0, -1, 0, "ABS32 in a field of 8 bytes" },
	{ ZC_R_AARCH64_ABS64, 8, -1, 0, 0, 0xFFFFFFFFU, "ABS64: any value (the low half is compared)" },
	{ ZC_R_AARCH64_ABS64, 4, 1, 0, -1, 0, "ABS64 in a field of 4 bytes" },
	{ ZC_R_AARCH64_PREL16, 2, 32767, 0, 0, 0x7FFF, "PREL16: the largest value" },
	{ ZC_R_AARCH64_PREL16, 2, -32768, 0, 0, 0x8000, "PREL16: the smallest value" },
	{ ZC_R_AARCH64_PREL16, 2, 32768, 0, -1, 0, "PREL16: one past the range" },
	{ ZC_R_AARCH64_PREL16, 2, -32769, 0, -1, 0, "PREL16: one before the range" },
	{ ZC_R_AARCH64_PREL32, 4, (((int64_t)1 << 31) - 1), 0, 0, 0x7FFFFFFFU, "PREL32: the largest value" },
	{ ZC_R_AARCH64_PREL32, 4, -((int64_t)1 << 31), 0, 0, 0x80000000U, "PREL32: the smallest value" },
	{ ZC_R_AARCH64_PREL32, 4, ((int64_t)1 << 31), 0, -1, 0, "PREL32: one past the range" },
	{ ZC_R_AARCH64_PREL32, 4, (-((int64_t)1 << 31) - 1), 0, -1, 0, "PREL32: one before the range" },
	{ ZC_R_AARCH64_PREL64, 8, 5, 0, 0, 5, "PREL64: any value" },
	{ ZC_R_AARCH64_PREL64, 2, 5, 0, -1, 0, "PREL64 in a field of 2 bytes" },
	{ ZC_R_AARCH64_JUMP26, 4, 8, 0x14000000U, 0, 0x14000002U, "JUMP26 resolved: B +8" },
	{ ZC_R_AARCH64_CALL26, 4, -4, 0x94000000U, 0, 0x97FFFFFFU, "CALL26 resolved: BL -4" },
	{ ZC_R_AARCH64_CALL26, 8, 8, 0x94000000U, -1, 0, "CALL26 in a field of 8 bytes" },
	{ ZC_R_AARCH64_CALL26, 2, 8, 0x94000000U, -1, 0, "CALL26 in a field of 2 bytes" },
	{ ZC_R_AARCH64_CONDBR19, 4, 134217728, 0x54000000U, -1, 0, "CONDBR19 out of range" },
	{ ZC_R_AARCH64_ADR_PREL_LO21, 4, 5, 0x10000000U, 0, 0x30000020U, "ADR_PREL_LO21 resolved: +5" },
	{ ZC_R_AARCH64_ADD_ABS_LO12_NC, 4, 0x123, 0x91000000U, 0, 0x91048C00U, "ADD_ABS_LO12_NC of a constant" },
	{ ZC_R_AARCH64_ADD_ABS_LO12_NC, 4, 4095, 0x91000000U, 0, 0x913FFC00U, "ADD_ABS_LO12_NC of a difference: the largest immediate" },
	{ ZC_R_AARCH64_ADD_ABS_LO12_NC, 4, 4096, 0x91000000U, -1, 0, "ADD_ABS_LO12_NC of a difference: one past 12 bits" },
	{ ZC_R_AARCH64_ADD_ABS_LO12_NC, 4, -1, 0x91000000U, -1, 0, "ADD_ABS_LO12_NC of a difference: a negative value" },
	{ ZC_R_AARCH64_MOVW_UABS_G0, 4, 0xF0, 0xD2800006U, 0, 0xD2801E06U, "MOVW_UABS_G0 of a difference" },
	{ ZC_R_AARCH64_MOVW_SABS_G0, 4, -1, 0xD2800006U, 0, 0x92800006U, "MOVW_SABS_G0: -1 is a movn of 0" },
	{ ZC_R_AARCH64_MOVW_SABS_G0, 4, -65536, 0x52800006U, 0, 0x129FFFE6U, "MOVW_SABS_G0: the smallest value, 32-bit" },
	{ ZC_R_AARCH64_MOVW_SABS_G0, 4, 65535, 0x92800006U, 0, 0xD29FFFE6U, "MOVW_SABS_G0: the largest value turns a movn into a movz" },
	{ ZC_R_AARCH64_MOVW_SABS_G0, 4, -65537, 0xD2800006U, -1, 0, "MOVW_SABS_G0: one before the range" },
	{ ZC_R_AARCH64_MOVW_SABS_G0, 4, 65536, 0xD2800006U, -1, 0, "MOVW_SABS_G0: one past the range" },
	{ ZC_R_AARCH64_LD_PREL_LO19, 4, 8, 0x58000001U, 0, 0x58000041U, "LD_PREL_LO19 resolved: ldr literal +8" },
	{ ZC_R_AARCH64_ADR_PREL_PG_HI21, 4, 4096, 0x90000000U, 1, 0, "ADR_PREL_PG_HI21 stays a relocation" },
	{ ZC_R_AARCH64_ADR_GOT_PAGE, 4, 4096, 0x90000000U, 1, 0, "ADR_GOT_PAGE stays a relocation" },
	{ ZC_R_AARCH64_LD64_GOT_LO12_NC, 4, 8, 0xF9400000U, 1, 0, "LD64_GOT_LO12_NC stays a relocation" },
	{ ZC_R_AARCH64_TLSGD_ADR_PAGE21, 4, 4096, 0x90000000U, 1, 0, "TLSGD_ADR_PAGE21 stays a relocation" },
	{ ZC_R_AARCH64_TLSGD_ADD_LO12_NC, 4, 8, 0x91000000U, 1, 0, "TLSGD_ADD_LO12_NC stays a relocation" },
	{ ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21, 4, 4096, 0x90000000U, 1, 0, "TLSIE_ADR_GOTTPREL_PAGE21 stays a relocation" },
	{ ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC, 4, 8, 0xF9400000U, 1, 0, "TLSIE_LD64_GOTTPREL_LO12_NC stays a relocation" },
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12, 4, 4096, 0x91400000U, 1, 0, "TLSLE_ADD_TPREL_HI12 stays a relocation" },
	{ ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC, 4, 8, 0x91000000U, 1, 0, "TLSLE_ADD_TPREL_LO12_NC stays a relocation" },
	{ 4242, 4, 0, 0, -1, 0, "an unknown type is refused" }
};

static void check_target_operations(void);

/*
 * Checks the fixup writer, the relocation of data words, the modifiers, the padding and the directive of the assembler's operation table, called directly.
 */
static void
check_target_operations(void)
{
	static const struct {
		unsigned size;
		int pc_relative;
		unsigned modifier;
		uint32_t type;
	} data_cases[] = {
		{ 2, 0, 0, ZC_R_AARCH64_ABS16 }, { 4, 0, 0, ZC_R_AARCH64_ABS32 }, { 8, 0, 0, ZC_R_AARCH64_ABS64 },
		{ 2, 1, 0, ZC_R_AARCH64_PREL16 }, { 4, 1, 0, ZC_R_AARCH64_PREL32 }, { 8, 1, 0, ZC_R_AARCH64_PREL64 },
		{ 1, 0, 0, 0 }, { 1, 1, 0, 0 }, { 16, 0, 0, 0 }, { 3, 0, 0, 0 }, { 4, 0, 2, 0 }, { 8, 1, 5, 0 }, { 2, 0, 3, 0 }
	};
	static const struct {
		const char *name;
		unsigned number;
	} modifier_cases[] = {
		{ "lo12", 2 }, { "got", 3 }, { "got_lo12", 4 }, { "tprel_hi12", 5 }, { "tprel_lo12_nc", 6 }, { "gottprel", 7 }, { "gottprel_lo12", 8 },
		{ "tlsgd", 9 }, { "tlsgd_lo12", 10 }, { "plt", 0 }, { "LO12", 0 }, { "", 0 }, { "lo12x", 0 }, { "gotpcrel", 0 }
	};
	static const char *const accepted_arch[] = {
		".arch armv8-a\n\tnop\n", ".arch armv8-a+fp+simd\n\tnop\n", ".arch armv8-a+crc+crypto\n\tnop\n",
		".arch armv8.1-a\n\tnop\n", ".arch armv8.1-a+lse\n\tnop\n"
	};
	struct as_ctx context;
	struct zc_diag diag;
	struct as_fixup fixup;
	struct as_lexer lexer;
	struct zc_loc location;
	struct zc_obj obj;
	unsigned char place[16];
	unsigned char padding[16];
	uint32_t type;
	uint64_t value;
	unsigned index;
	int status;

	/* A context with only the diagnostic sink, which is all the fixup writer uses. */
	open_diagnostic_stream();
	zc_diag_init(&diag, "test_a64_enc", diagnostic_stream);
	memset(&context, 0, sizeof(context));
	context.diag = &diag;

	/* Every case of the fixup table: the status, and the field written. */
	for (index = 0;
	     index < sizeof(fixup_cases) / sizeof(fixup_cases[0]);
	     index++) {
		memset(place, 0xEE, sizeof(place));
		memset(&fixup, 0, sizeof(fixup));
		fixup.reloc_type = fixup_cases[index].type;
		fixup.size = fixup_cases[index].size;
		if (fixup_cases[index].before != 0)
			zc_put_le(place, fixup_cases[index].before, 4);
		status = a64_as_target_ops.apply_fixup(&context, &fixup, place, fixup_cases[index].value);
		check_count++;
		if (status != fixup_cases[index].status) {
			sprintf(check_message, "fixup type %u with %ld gives status %d, expected %d (%s)", (unsigned)fixup_cases[index].type, (long)fixup_cases[index].value, status, fixup_cases[index].status, fixup_cases[index].derivation);
			check_fail(__FILE__, __LINE__, check_message);
			continue;
		}
		if (status == 0) {
			value = zc_get_le(place, fixup_cases[index].size < 4 ? fixup_cases[index].size : 4);
			check_count++;
			if (value != fixup_cases[index].after) {
				sprintf(check_message, "fixup type %u with %ld wrote 0x%lx, expected 0x%lx (%s)", (unsigned)fixup_cases[index].type, (long)fixup_cases[index].value, (unsigned long)value, (unsigned long)fixup_cases[index].after, fixup_cases[index].derivation);
				check_fail(__FILE__, __LINE__, check_message);
			}
		}
	}

	/* A 64-bit field is written in full, and a 16-bit or 32-bit field does not touch the bytes after it. */
	memset(place, 0xEE, sizeof(place));
	memset(&fixup, 0, sizeof(fixup));
	fixup.reloc_type = ZC_R_AARCH64_ABS64;
	fixup.size = 8;
	status = a64_as_target_ops.apply_fixup(&context, &fixup, place, -2);
	CHECK(status == 0 && zc_get_le(place, 8) == 0xFFFFFFFFFFFFFFFEUL && place[8] == 0xEE);
	memset(place, 0xEE, sizeof(place));
	fixup.reloc_type = ZC_R_AARCH64_ABS16;
	fixup.size = 2;
	status = a64_as_target_ops.apply_fixup(&context, &fixup, place, 0x1234);
	CHECK(status == 0 && place[0] == 0x34 && place[1] == 0x12 && place[2] == 0xEE);

	/* The relocation of a data word: by size, relative or not, and none with a modifier. */
	for (index = 0;
	     index < sizeof(data_cases) / sizeof(data_cases[0]);
	     index++) {
		type = a64_as_target_ops.data_reloc(data_cases[index].size, data_cases[index].pc_relative, data_cases[index].modifier);
		check_count++;
		if (type != data_cases[index].type) {
			sprintf(check_message, "the relocation of a data word of %u bytes (relative %d, modifier %u) is %u, expected %u", data_cases[index].size, data_cases[index].pc_relative, data_cases[index].modifier, (unsigned)type, (unsigned)data_cases[index].type);
			check_fail(__FILE__, __LINE__, check_message);
		}
	}

	/* The names of the modifiers. */
	for (index = 0;
	     index < sizeof(modifier_cases) / sizeof(modifier_cases[0]);
	     index++)
		CHECK_U64(a64_as_target_ops.modifier(modifier_cases[index].name), modifier_cases[index].number);

	/* The padding of code is nop words, and any other size than a multiple of 4 cannot be filled. */
	memset(padding, 0, sizeof(padding));
	CHECK_I64(a64_as_target_ops.fill_code(padding, 16), 0);
	CHECK_U64(zc_get_le(padding, 4), 0xD503201FU);
	CHECK_U64(zc_get_le(padding + 12, 4), 0xD503201FU);
	CHECK_I64(a64_as_target_ops.fill_code(padding, 0), 0);
	CHECK_I64(a64_as_target_ops.fill_code(padding, 6), -1);
	CHECK_I64(a64_as_target_ops.fill_code(padding, 2), -1);
	CHECK_I64(a64_as_target_ops.fill_code(padding, 5), -1);

	/* The directive callback leaves a directive that is not its own to the core. */
	memset(&location, 0, sizeof(location));
	as_lex_init(&lexer, "", 0, &location, &diag);
	status = a64_as_target_ops.directive(&context, "balign", &lexer);
	CHECK_I64(status, 0);
	as_lex_free(&lexer);

	/* .arch takes the baseline or Armv8.1, with or without an extension list. */
	for (index = 0;
	     index < sizeof(accepted_arch) / sizeof(accepted_arch[0]);
	     index++) {
		status = assemble_text(accepted_arch[index], &obj, &diag);
		CHECK(status == 0 && diag.error_count == 0);
		zc_obj_free(&obj);
	}
}

/*
 * Checks the data words an assembled difference of two labels becomes, and the range of each size.
 */
static void
test_a64_as_data_fixups(void)
{
	static const unsigned char expected[] = {
		0x1F, 0x20, 0x03, 0xD5, 0x1F, 0x20, 0x03, 0xD5,		/* two nops */
		0x04, 0x00, 0x00, 0x00,					/* .word .L2-.L1 = 4 */
		0x04, 0x00,						/* .hword .L2-.L1 */
		0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,		/* .quad .L2-.L1 */
		0xFC, 0xFF, 0xFF, 0xFF,					/* .word .L1-.L2 = -4 */
		0xFC, 0xFF						/* .hword .L1-.L2 */
	};
	static const char *const refused[] = {
		".L1:\n\t.skip 70000\n.L2:\n\t.hword .L2-.L1\n",
		".L1:\n\t.skip 40000\n.L2:\n\t.hword .L1-.L2\n",
		".L1:\n\t.skip 3000000000\n.L2:\n\t.word .L1-.L2\n"
	};
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	unsigned index;
	int status;

	/* The labels of a jump table: the differences are constants of the object and the words are written at once. */
	status = assemble_text(".L1:\n\tnop\n.L2:\n\tnop\n\t.word .L2-.L1\n\t.hword .L2-.L1\n\t.quad .L2-.L1\n\t.word .L1-.L2\n\t.hword .L1-.L2\n", &obj, &diag);
	check_count++;
	section = text_section(&obj);
	if (status != 0 || section->data.length != sizeof(expected)) {
		check_fail(__FILE__, __LINE__, "the differences of two labels assemble to the right number of bytes");
	} else {
		CHECK_MEM(section->data.data, expected, sizeof(expected));
		CHECK(section->relocs.count == 0);
	}
	zc_obj_free(&obj);

	/* A value the size cannot hold. */
	for (index = 0;
	     index < sizeof(refused) / sizeof(refused[0]);
	     index++) {
		status = assemble_text(refused[index], &obj, &diag);
		check_count++;
		if (status == 0 && diag.error_count == 0)
			check_fail(__FILE__, __LINE__, "a difference that does not fit its size was accepted");
		zc_obj_free(&obj);
	}

	/* The writer of the fixups and the other operations of the table, called directly. */
	check_target_operations();
}

/*
 * Checks .xword and .dword (64-bit words) and .variant_pcs (the st_other bit of its symbol, defined before, after or nowhere).
 */
static void
test_a64_as_directives(void)
{
	static const char *const marked[] = {
		"foo:\n\tret\n\t.variant_pcs foo\n",
		"\t.variant_pcs foo\nfoo:\n\tret\n",
		"\t.variant_pcs foo\n"
	};
	static const unsigned char five[8] = { 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	unsigned index;
	unsigned number;
	int found;
	int different;
	int status;

	/* .xword writes a word of 8 bytes, least significant byte first. */
	status = assemble_text("\t.xword 5\n", &obj, &diag);
	check_count++;
	section = text_section(&obj);
	if (status != 0 || section->data.length != sizeof(five))
		check_fail(__FILE__, __LINE__, ".xword writes 8 bytes");
	else
		CHECK_MEM(section->data.data, five, sizeof(five));
	zc_obj_free(&obj);

	/* .dword of a symbol leaves an absolute relocation of 64 bits. */
	status = assemble_text("\t.dword foo\n", &obj, &diag);
	check_count++;
	section = text_section(&obj);
	if (status != 0 || section->relocs.count != 1) {
		check_fail(__FILE__, __LINE__, ".dword of a symbol leaves one relocation");
	} else {
		reloc = zc_vec_at(&section->relocs, 0);
		CHECK(reloc->type == ZC_R_AARCH64_ABS64);
	}
	zc_obj_free(&obj);

	/* .variant_pcs sets bit 0x80 of st_other, and an undefined symbol goes out as an external reference. */
	for (index = 0;
	     index < sizeof(marked) / sizeof(marked[0]);
	     index++) {
		status = assemble_text(marked[index], &obj, &diag);
		check_count++;
		if (status != 0 || diag.error_count != 0) {
			check_fail(__FILE__, __LINE__, ".variant_pcs did not assemble");
			zc_obj_free(&obj);
			continue;
		}

		/* Looks the symbol up in the object. */
		found = 0;
		for (number = 0;
		     number < obj.symbols.count;
		     number++) {
			symbol = zc_obj_symbol_at(&obj, number);
			different = strcmp(symbol->name, "foo");
			if (different == 0) {
				found = 1;
				CHECK(symbol->other == 0x80);
				if (symbol->section == ZC_OBJ_UNDEF)
					CHECK(symbol->binding == ZC_STB_GLOBAL);
			}
		}
		CHECK(found);
		zc_obj_free(&obj);
	}
}

/*
 * Checks a64_logical_immediate on the table of runs of ones and on the values that no field describes.
 */
static void
test_a64_logical_immediate_vectors(void)
{
	unsigned n;
	unsigned immr;
	unsigned imms;
	unsigned index;
	int status;

	/* Each case of the table: the three fields that were worked out by hand. */
	for (index = 0;
	     index < sizeof(logical_cases) / sizeof(logical_cases[0]);
	     index++) {
		n = 99;
		immr = 99;
		imms = 99;
		status = a64_logical_immediate(logical_cases[index].value, logical_cases[index].width, &n, &immr, &imms);
		check_count++;
		if (status != 1 || n != logical_cases[index].n || immr != logical_cases[index].immr || imms != logical_cases[index].imms) {
			sprintf(check_message, "0x%lx as %u bits is N %u immr %u imms %u (status %d), expected N %u immr %u imms %u (%s)", (unsigned long)logical_cases[index].value, logical_cases[index].width,
				n, immr, imms, status, logical_cases[index].n, logical_cases[index].immr, logical_cases[index].imms, logical_cases[index].derivation);
			check_fail(__FILE__, __LINE__, check_message);
		}
	}

	/* The values with no field: none of these may be reported as encodable. */
	for (index = 0;
	     index < sizeof(logical_refused64) / sizeof(logical_refused64[0]);
	     index++) {
		status = a64_logical_immediate(logical_refused64[index], 64, &n, &immr, &imms);
		CHECK_I64(status, 0);
	}

	/* The 32-bit empty and full values, a width that is not 32 or 64, and the upper half of a 32-bit value (not looked at). */
	CHECK_I64(a64_logical_immediate(0, 32, &n, &immr, &imms), 0);
	CHECK_I64(a64_logical_immediate(0xFFFFFFFFUL, 32, &n, &immr, &imms), 0);
	CHECK_I64(a64_logical_immediate(0xFFFFFFFF00000000UL, 32, &n, &immr, &imms), 0);
	CHECK_I64(a64_logical_immediate(0xFF, 16, &n, &immr, &imms), 0);
	CHECK_I64(a64_logical_immediate(0xFF, 0, &n, &immr, &imms), 0);
	CHECK_I64(a64_logical_immediate(0xFF, 128, &n, &immr, &imms), 0);
	CHECK_I64(a64_logical_immediate(0x00000000FFFF0000UL | ((uint64_t)0x12345678UL << 32), 32, &n, &immr, &imms), 1);
	CHECK_U64(immr, 16);
	CHECK_U64(imms, 15);
}

/*
 * Checks a64_add_immediate on the boundaries of the 12-bit field and its shifted form.
 */
static void
test_a64_add_immediate_vectors(void)
{
	unsigned imm12;
	unsigned shift12;
	unsigned index;
	uint64_t value;
	int status;

	/* Each case of the table. */
	for (index = 0;
	     index < sizeof(add_cases) / sizeof(add_cases[0]);
	     index++) {
		imm12 = 99;
		shift12 = 99;
		status = a64_add_immediate(add_cases[index].value, &imm12, &shift12);
		check_count++;
		if (status != add_cases[index].ok || (status != 0 && (imm12 != add_cases[index].imm12 || shift12 != add_cases[index].shift12))) {
			sprintf(check_message, "0x%lx gives status %d imm12 %u shift %u, expected status %d imm12 %u shift %u", (unsigned long)add_cases[index].value, status, imm12, shift12,
				add_cases[index].ok, add_cases[index].imm12, add_cases[index].shift12);
			check_fail(__FILE__, __LINE__, check_message);
		}
	}

	/* Every multiple of 4096 up to 0xFFF000 is a shifted immediate, and the numbers between are not. */
	for (value = 4096;
	     value <= 0xFFF000UL;
	     value += 4096) {
		status = a64_add_immediate(value, &imm12, &shift12);
		CHECK_I64(status, 1);
		CHECK_U64(imm12, value >> 12);
		CHECK_U64(shift12, 1);
		status = a64_add_immediate(value + 1, &imm12, &shift12);
		CHECK_I64(status, 0);
	}
}

/*
 * Checks a64_patch_field on each relocation type, with a field of ones to see it replaced and a value at each end of its range.
 */
static void
test_a64_patch_field(void)
{
	const char *message;
	uint32_t word;
	unsigned index;
	int status;

	/* Each case of the table. */
	for (index = 0;
	     index < sizeof(patch_cases) / sizeof(patch_cases[0]);
	     index++) {
		word = patch_cases[index].before;
		message = NULL;
		status = a64_patch_field(patch_cases[index].type, &word, patch_cases[index].value, &message);
		check_count++;
		if (patch_cases[index].ok) {
			if (status != 0 || word != patch_cases[index].after) {
				sprintf(check_message, "type %u on 0x%08lX with %ld gives status %d word 0x%08lX, expected 0x%08lX (%s)", (unsigned)patch_cases[index].type,
					(unsigned long)patch_cases[index].before, (long)patch_cases[index].value, status, (unsigned long)word, (unsigned long)patch_cases[index].after, patch_cases[index].derivation);
				check_fail(__FILE__, __LINE__, check_message);
			}
		} else if (status == 0 || message == NULL || word != patch_cases[index].before) {
			sprintf(check_message, "type %u with %ld was accepted or changed the word, or gave no message (%s)", (unsigned)patch_cases[index].type, (long)patch_cases[index].value, patch_cases[index].derivation);
			check_fail(__FILE__, __LINE__, check_message);
		}
	}
}

/*
 * Checks the differences of two labels in a mov or an add, and the literal pool of "ldr Xt, =value".
 *
 * Every word is worked out by hand: a movz is 0xD2800000 (0x52800000 for a
 * 32-bit register) with the chunk at bit 5 and the register in bits 4:0, a
 * negative difference is a movn, 0x92800000 (0x12800000), of its complement, an
 * add of an immediate is 0x91000000 with the immediate at bit 10, a load of a
 * literal is 0x58000000 (0x18000000 for a 32-bit register) with the offset
 * in words at bit 5 from the instruction to the word, and a pool word is
 * aligned to its size.
 */
static void
test_a64_enc_literals_and_differences(void)
{
	static const char difference_text[] =
		"a:\n\tmov x6, #(b - a)\n\tmov w7, #(b - a)\n\tadd x9, x2, #(b - a)\n\tsub x9, x2, #(b - a)\n\tcmp x2, #(b - a)\n\tadds x3, x4, #(b - a)\n"
		"\tmov x5, #(a - b)\n\tmov w5, #(a - b)\n\tmov x4, #(a - c)\n\tmov x3, #(c - a - 1)\n\t.skip 184\nb:\n\tnop\n\t.skip 65308\nc:\n";
	static const uint32_t difference_words[] = {
		0xD2801C06U, 0x52801C07U, 0x91038049U, 0xD1038049U, 0xF103805FU, 0xB1038083U,
		0x92801BE5U, 0x12801BE5U, 0x929FFFE4U, 0xD29FFFE3U
	};
	static const char *const literal_text[] = {
		/* A symbol: the load at 0 reaches the pool at 8, after the nop. */
		"\tldr x0, =sym\n\tnop\n",
		/* A pool word written where the directive is: the padding takes the word to 8. */
		"\tldr x0, =sym\n\t.ltorg\n\tnop\n",
		/* The same directive under its other name. */
		"\tldr x0, =sym\n\t.pool\n\tnop\n",
		/* A 32-bit value: the load of a 32-bit register reads a word of 4 bytes. */
		"\tldr w0, =0x12345678\n\tnop\n",
		/* A 64-bit constant, asked for twice: one word serves both. */
		"\tldr x0, =0x123456789\n\tldr x1, =0x123456789\n",
		/* A symbol with an addend: every request has a word of its own. */
		"\tldr x0, =sym+8\n\tldr x1, =sym+8\n"
	};
	static const uint32_t literal_words_0[] = { 0x58000040U, 0xD503201FU, 0, 0 };
	static const uint32_t literal_words_1[] = { 0x58000040U, 0, 0, 0, 0xD503201FU };
	static const uint32_t literal_words_3[] = { 0x18000040U, 0xD503201FU, 0x12345678U };
	static const uint32_t literal_words_4[] = { 0x58000040U, 0x58000021U, 0x23456789U, 0x00000001U };
	static const uint32_t literal_words_5[] = { 0x58000040U, 0x58000061U, 0, 0, 0, 0 };
	static const uint32_t move_words[] = { 0xD2800000U, 0xD2A00020U, 0xD2C00040U, 0xD2E00060U, 0x52800080U, 0x52A000A5U, 0xD29FFFE7U };
	static const char move_text[] = "\tldr x0, =0\n\tldr x0, =0x10000\n\tldr x0, =0x200000000\n\tldr x0, =0x3000000000000\n\tldr w0, =4\n\tldr w5, =0x50000\n\tldr x7, =0xffff\n";
	static const char *const refused[] = {
		"str x0, =1", "ldr sp, =1", "ldr w0, =0x100000000", "ldr x0, =:lo12:foo", "mov x0, =1", "add x0, x1, =1", "ldr x0, =", "ldr q0, =1",
		"add x0, x1, #(foo - 1b)"
	};
	static const char *const too_far[] = {
		"a:\n\tmov x1, #(b - a)\n\t.skip 70000\nb:\n",
		"a:\n\tmov x1, #(a - b)\n\t.skip 65533\nb:\n",
		"a:\n\tmovz x1, #(a - b)\n\t.skip 8\nb:\n",
		"a:\n\tadd x1, x2, #(b - a)\n\t.skip 5000\nb:\n",
		"a:\n\tadd x1, x2, #(a - b)\n\t.skip 8\nb:\n",
		"a:\n\tadd x1, x2, #(b - a), lsl #12\n\t.skip 8\nb:\n",
		"a:\n\tmov x1, #(far - a)\n\t.section .other, \"ax\"\nfar:\n\tnop\n",
		"a:\n\tadd x1, x2, #(far - a)\n\t.section .other, \"ax\"\nfar:\n\tnop\n",
		"a:\n\tmov x1, #(ext - a)\n",
		"a:\n\tmovk x1, #(b - a)\n\t.skip 8\nb:\n",
		"a:\n\tmovn x1, #(b - a)\n\t.skip 8\nb:\n",
		"a:\n\tldr x1, [x2, #(b - a)]\n\t.skip 8\nb:\n",
		"a:\n\tb (b - a)\n\t.skip 8\nb:\n"
	};
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	unsigned index;
	int status;

	/* A difference of two labels of one section in an immediate is a number once the labels are placed. */
	status = assemble_text(difference_text, &obj, &diag);
	check_count++;
	section = text_section(&obj);
	if (status != 0 || diag.error_count != 0 || section->relocs.count != 0) {
		check_fail(__FILE__, __LINE__, "the differences of two labels in a mov and an add assemble without a relocation");
	} else {
		for (index = 0;
		     index < sizeof(difference_words) / sizeof(difference_words[0]);
		     index++) {
			check_count++;
			if (word_at(section, index) != difference_words[index]) {
				sprintf(check_message, "difference %u is 0x%08lX, expected 0x%08lX", index, (unsigned long)word_at(section, index), (unsigned long)difference_words[index]);
				check_fail(__FILE__, __LINE__, check_message);
			}
		}
	}
	zc_obj_free(&obj);

	/* A difference that cannot be a number there, or that does not fit, is an error and never a relocation. */
	for (index = 0;
	     index < sizeof(too_far) / sizeof(too_far[0]);
	     index++) {
		status = assemble_text(too_far[index], &obj, &diag);
		check_count++;
		if (status == 0 && diag.error_count == 0) {
			sprintf(check_message, "[%.100s] was accepted", too_far[index]);
			check_fail(__FILE__, __LINE__, check_message);
		}
		zc_obj_free(&obj);
	}

	/* The values that are one chunk of the register are moves, and read no memory. */
	check_program(move_text, move_words, sizeof(move_words) / sizeof(move_words[0]), 0);

	/* The loads from the pool: where the pool is written, the alignment, the sharing and the relocations. */
	check_program(literal_text[0], literal_words_0, 4, 1);
	check_program(literal_text[1], literal_words_1, 5, 1);
	check_program(literal_text[2], literal_words_1, 5, 1);
	check_program(literal_text[3], literal_words_3, 3, 0);
	check_program(literal_text[4], literal_words_4, 4, 0);
	check_program(literal_text[5], literal_words_5, 6, 2);

	/* The relocation of a pool word is the absolute address of its symbol, with the addend, at the word. */
	status = assemble_text(literal_text[0], &obj, &diag);
	check_count++;
	section = text_section(&obj);
	if (status != 0 || section->relocs.count != 1) {
		check_fail(__FILE__, __LINE__, "a symbol in the literal pool leaves one relocation");
	} else {
		reloc = zc_vec_at(&section->relocs, 0);
		check_count++;
		if (reloc->type != ZC_R_AARCH64_ABS64 || reloc->offset != 8 || reloc->addend != 0) {
			sprintf(check_message, "the pool word's relocation is type %u at %lu with addend %ld", (unsigned)reloc->type, (unsigned long)reloc->offset, (long)reloc->addend);
			check_fail(__FILE__, __LINE__, check_message);
		}
	}
	zc_obj_free(&obj);

	/* The words that cannot be loaded this way. */
	for (index = 0;
	     index < sizeof(refused) / sizeof(refused[0]);
	     index++)
		check_rejected(refused[index]);
}

/*
 * Checks the acquire and release forms, the exclusive loops as the code generator writes them, the fences, and the thread-local sequences.
 */
static void
test_a64_enc_atomics_tls(void)
{
	/* A read-modify-write loop: load-exclusive, the operation, store-exclusive, and a branch back while the store failed. */
	static const char modify_text[] = "1:\tldaxr x12, [x9]\n\tadd x13, x12, x10\n\tstlxr w15, x13, [x9]\n\tcbnz w15, 1b\n";
	static const uint32_t modify_words[] = {
		0xC85FFC00U | (9U << 5) | 12U,					/* LDAXR 64-bit: Rn 9, Rt 12 */
		0x8B000000U | (10U << 16) | (12U << 5) | 13U,			/* ADD (shifted register) */
		0xC800FC00U | (15U << 16) | (9U << 5) | 13U,			/* STLXR 64-bit: Rs 15, Rn 9, Rt 13 */
		0x35000000U | (0x7FFFDU << 5) | 15U				/* CBNZ 32-bit, -12 bytes: imm19 = -3 */
	};
	/* A compare-and-swap loop with its failure path: clrex clears the monitor. */
	static const char swap_text[] = "1:\tldaxr x12, [x9]\n\tcmp x12, x10\n\tb.ne 2f\n\tstlxr w15, x11, [x9]\n\tcbnz w15, 1b\n\tb 3f\n2:\tclrex\n3:\n";
	static const uint32_t swap_words[] = {
		0xC85FFC00U | (9U << 5) | 12U,					/* LDAXR */
		0xEB000000U | (10U << 16) | (12U << 5) | 31U,			/* SUBS (shifted register), Rd 31: cmp x12, x10 */
		0x54000000U | (4U << 5) | 1U,					/* B.NE, +16 bytes: imm19 = 4 */
		0xC800FC00U | (15U << 16) | (9U << 5) | 11U,			/* STLXR Rs 15, Rt 11 */
		0x35000000U | (0x7FFFCU << 5) | 15U,				/* CBNZ 32-bit, -16 bytes: imm19 = -4 */
		0x14000002U,							/* B, +8 bytes */
		0xD503305FU | (15U << 8)					/* CLREX with CRm = 15 */
	};
	/* General-dynamic, local-exec and initial-exec thread-local sequences. */
	static const char dynamic_text[] = "\tadrp x0, :tlsgd:foo\n\tadd x0, x0, :tlsgd_lo12:foo\n\tbl __tls_get_addr\n\tnop\n";
	static const uint32_t dynamic_words[] = { 0x90000000U, 0x91000000U, 0x94000000U, 0xD503201FU };
	static const char local_text[] = "\tmrs x1, tpidr_el0\n\tadd x0, x1, #:tprel_hi12:foo, lsl #12\n\tadd x0, x0, #:tprel_lo12_nc:foo\n";
	static const uint32_t local_words[] = {
		0xD5200000U | (3U << 19) | (3U << 16) | (13U << 12) | (2U << 5) | 1U,	/* MRS x1, TPIDR_EL0 */
		0x91000000U | (1U << 22) | (1U << 5),				/* ADD x0, x1, #0, lsl #12 */
		0x91000000U							/* ADD x0, x0, #0 */
	};
	static const char initial_text[] = "\tadrp x0, :gottprel:foo\n\tldr x0, [x0, #:gottprel_lo12:foo]\n\tmrs x1, tpidr_el0\n\tadd x0, x0, x1\n";
	static const uint32_t initial_words[] = {
		0x90000000U,							/* ADRP x0 */
		0xF9400000U,							/* LDR x0, [x0] */
		0xD5200000U | (3U << 19) | (3U << 16) | (13U << 12) | (2U << 5) | 1U,	/* MRS x1, TPIDR_EL0 */
		0x8B000000U | (1U << 16) | 0U					/* ADD x0, x0, x1 */
	};
	static const char fence_text[] = "\tdmb ishld\n\tdmb ish\n\tldar x0, [x1]\n\tstlr w2, [sp]\n";
	static const uint32_t fence_words[] = {
		0xD50330BFU | (9U << 8),					/* DMB ISHLD: CRm = 1001 */
		0xD50330BFU | (11U << 8),					/* DMB ISH: CRm = 1011 */
		0xC8DFFC00U | (1U << 5),					/* LDAR 64-bit */
		0x889FFC00U | (31U << 5) | 2U					/* STLR 32-bit */
	};
	struct a64_asm_operand operands[3];

	/* Every row of the table. */
	run_vectors(atomic_vectors, sizeof(atomic_vectors) / sizeof(atomic_vectors[0]));

	/* The loops of the code generator, as programs: the backward branches resolve, the three thread-local forms leave their relocations. */
	check_program(modify_text, modify_words, 4, 0);
	check_program(swap_text, swap_words, 7, 0);
	check_program(dynamic_text, dynamic_words, 4, 3);
	check_program(local_text, local_words, 3, 2);
	check_program(initial_text, initial_words, 4, 2);
	check_program(fence_text, fence_words, 4, 0);

	/* The status register of a store-exclusive is the first operand, built by hand. */
	operands[0] = make_register(A64_X15, 4);
	operands[1] = make_register(A64_X13, 8);
	operands[2] = make_memory(A64_X9, A64_MEM_OFFSET, 0);
	check_encoded("stlxr w15, x13, [x9]", "stlxr", 3, operands, 0xC80FFD2DU);
	operands[0] = make_register(A64_X13, 4);
	check_refused("stlxr w13, x13, [x9]", "stlxr", 3, operands);
	operands[0] = make_register(A64_X9, 4);
	check_refused("stlxr w9, x13, [x9]", "stlxr", 3, operands);
	operands[0] = make_register(A64_XZR, 4);
	operands[2] = make_memory(A64_SP, A64_MEM_OFFSET, 0);
	check_encoded("stlxr wzr, x13, [sp]", "stlxr", 3, operands, 0xC81FFFEDU);
}

/*
 * Checks that the thread-local sequences name the variable itself, not the section and an offset of it.
 */
static void
test_a64_enc_tls_local_symbol(void)
{
	static const char text[] =
		".section .tdata,\"awT\",%progbits\na: .word 1\nb: .word 2\n.text\n"
		"\tadrp x0, :tlsgd:b\n\tadd x0, x0, :tlsgd_lo12:b\n"
		"\tadrp x1, :gottprel:b\n\tldr x1, [x1, #:gottprel_lo12:b]\n"
		"\tadd x1, x2, #:tprel_lo12_nc:b\n";
	static const uint32_t types[] = { 513, 514, 541, 542, 551 };
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	unsigned index;
	int status;

	/* The text assembles. */
	status = assemble_text(text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		check_fail(__FILE__, __LINE__, "the thread-local text did not assemble");
		zc_obj_free(&obj);
		return;
	}

	/* Every relocation names the symbol b with the addend 0. */
	section = text_section(&obj);
	check_count++;
	if (section->relocs.count != 5) {
		check_fail(__FILE__, __LINE__, "the thread-local text did not leave 5 relocations");
		zc_obj_free(&obj);
		return;
	}
	for (index = 0;
	     index < 5;
	     index++) {
		reloc = zc_vec_at(&section->relocs, index);
		symbol = zc_obj_symbol_at(&obj, reloc->symbol);
		check_count++;
		if (reloc->type != types[index] || reloc->addend != 0 || strcmp(symbol->name, "b") != 0) {
			sprintf(check_message, "relocation %u is type %lu addend %ld symbol [%.40s], expected type %lu addend 0 symbol [b]", index, (unsigned long)reloc->type, (long)reloc->addend, symbol->name, (unsigned long)types[index]);
			check_fail(__FILE__, __LINE__, check_message);
		}
	}
	zc_obj_free(&obj);
}

/*
 * Checks the parts of an address written from a number, the TLS descriptor sequence with its .tlsdesccall, and what these refuse.
 */
static void
test_a64_enc_address_groups(void)
{
	/* The sequence of a descriptor: the call carries R_AARCH64_TLSDESC_CALL (569) at its own place and adds no word. */
	static const char sequence_text[] = "\tadrp x0, :tlsdesc:v\n\tldr x1, [x0, :tlsdesc_lo12:v]\n\tadd x0, x0, :tlsdesc_lo12:v\n\t.tlsdesccall v\n\tblr x1\n";
	static const uint32_t sequence_words[] = { 0x90000000U, 0xF9400001U, 0x91000000U, 0xD63F0020U };

	/* A word of .inst is an instruction, and another section in between moves nothing in this one. */
	static const char inst_text[] = "\t.tlsdesccall v\n\t.data\n\t.word 1\n\t.text\n\t.inst 0xD63F0020\n\tnop\n";
	static const uint32_t inst_words[] = { 0xD63F0020U, 0xD503201FU };

	/* Numbers set after their use: each group takes its 16 bits, hw as written. */
	static const char later_text[] =
		"\tmovz x0, :abs_g1:X\n\tmovk x0, :abs_g0_nc:X\n\t.set X, 0x12345678\n"
		"\tmovz x0, :abs_g3:Y\n\tmovk x0, :abs_g2_nc:Y\n\tmovk x0, :abs_g1_nc:Y\n\t.set Y, 0x1122334455667788\n"
		"\tmovz x0, :abs_g2:Z\n\t.set Z, 0x0000aaaabbbbcccc\n";
	static const uint32_t later_words[] = { 0xD2A24680U, 0xF28ACF00U, 0xD2E22440U, 0xF2C66880U, 0xF2AAACC0U, 0xD2D55540U };

	/* The highest group has no check, so a negative number set later gives its top bits. */
	static const char negative_text[] = "\tmovz x0, :abs_g3:W\n\t.set W, -2\n";
	static const uint32_t negative_words[] = { 0xD2FFFFE0U };

	/* An instruction in another section, at another offset, leaves the directive waiting for the one of its own. */
	static const char pushed_text[] = "\t.tlsdesccall v\n\t.pushsection .text.x,\"ax\"\n\tnop\n\t.popsection\n\tblr x1\n";
	static const uint32_t pushed_words[] = { 0xD63F0020U };

	/* Two directives may name one call. */
	static const char twice_text[] = "\t.tlsdesccall v\n\t.tlsdesccall w\n\tblr x1\n";

	/* A local label outside a thread-local section is named itself by each relocation of the sequence, as the descriptor belongs to it. */
	static const char label_text[] =
		".data\n\t.word 0\nb:\t.word 1\n.text\n\tadrp x0, :tlsdesc:b\n\tldr x1, [x0, :tlsdesc_lo12:b]\n"
		"\tadd x0, x0, :tlsdesc_lo12:b\n\t.tlsdesccall b\n\tblr x1\n";
	static const uint32_t label_types[] = { 562, 563, 564, 569 };
	const struct zc_obj_symbol *symbol;

	static const char *const refused[] = {
		/* A checked group has no bits above it, and a number set later is checked the same way. */
		"movz x0, :abs_g0:65536", "movz x0, :abs_g0:-1", "movz x0, :abs_g1:0x100000000", "movz x0, :abs_g2:0x1000000000000",
		"movz x0, :abs_g0:W\n.set W, 65536", "movz x0, :abs_g1:W\n.set W, 0x100000000", "movz x0, :abs_g0:W\n.set W, -1",
		"movz x0, :abs_g2:W\n.set W, -1",

		/* The group places the chunk itself, a w register has two, and only movz, movk and movn take one. */
		"movz w0, :abs_g2_nc:0", "movz w0, :abs_g3:0", "movz x0, :abs_g0:foo, lsl #0", "movz x0, :abs_g1:1, lsl #16",
		"mov x0, :abs_g0:foo", "add x0, x0, :abs_g0:foo", "ldr x0, [x1, :abs_g0:foo]", "movz x0, :abs_g0:1f-1b",

		/* A thread variable is a symbol, and so is what a d register takes from the GOT. */
		"adrp x0, :tlsdesc:5", "add x0, x0, :tlsdesc_lo12:5", "ldr x1, [x0, :tlsdesc_lo12:5]", "add x0, x0, :tprel_lo12:5",
		"add x0, x0, :dtprel_lo12:5", "ldr x1, [x0, :tprel_lo12:5]", "ldr d0, [x1, :got_lo12:5]", "add x0, x0, :dtprel_lo12:W\n.set W, 5",
		"ldr d0, [x1, :got_lo12:W]\n.set W, 5",

		/* A linker rewrites these loads into moves of an x register, so no other register or a store takes them. */
		"ldr d0, [x1, :gottprel_lo12:foo]", "ldr d1, [x0, :tlsdesc_lo12:foo]", "str x1, [x0, :tlsdesc_lo12:foo]",
		"ldr w1, [x0, :tlsdesc_lo12:foo]", "str d0, [x1, :got_lo12:foo]",

		/* Sizes and instructions that have no such relocation. */
		"ldr q0, [x0, :tprel_lo12:foo]", "ldr q0, [x0, :dtprel_lo12:foo]", "ldr q0, [x0, :got_lo12:foo]", "ldr s0, [x0, :got_lo12:foo]",
		"adr x0, :tlsdesc:foo", "ldr x0, :tlsdesc:foo", "adds x0, x0, :tlsdesc_lo12:foo", "sub x0, x0, :tprel_lo12:foo",

		/* .tlsdesccall names a variable and the instruction written next. */
		".tlsdesccall v+8\nblr x1", ".tlsdesccall 4\nblr x1", ".tlsdesccall\nblr x1", ".tlsdesccall v, w\nblr x1",
		".tlsdesccall v", ".tlsdesccall v\n.data\n.word 1", "nop\n.tlsdesccall v\n.p2align 4\nblr x1",
		".tlsdesccall v\n.balign 16\nblr x1", ".tlsdesccall v\n.word 0\nret", ".tlsdesccall v\n.section .text.b\nnop",

		/* Bytes may follow the directive and still no instruction be there: a literal pool, gaps and data at its place. */
		"ldr x3, =0x123456789\nret\n.tlsdesccall v", ".tlsdesccall v\n.skip 4", ".tlsdesccall v\n.org 8",
		".tlsdesccall v\n.word 7", ".tlsdesccall v\n.byte 1, 2, 3, 4", ".tlsdesccall v\n.ascii \"abcd\"",
		".tlsdesccall v\n.word 0\n.tlsdesccall w\nblr x1",
		".tlsdesccall v\n.section .text.b,\"ax\"\n.tlsdesccall w\nblr x1\n.text\n.word 0\nnop",

		/* An instruction at the same offset of another section is not the one named. */
		".tlsdesccall v\n.pushsection .text.x,\"ax\"\nnop\n.popsection",

		/* A number set after its use is no variable either, for each access that leaves a relocation. */
		".tlsdesccall W\nblr x1\n.set W, 5",
		"add x0, x0, :tprel_lo12:W\n.set W, 8", "ldrb w0, [x0, :tprel_lo12:W]\n.set W, 8", "ldrh w0, [x0, :tprel_lo12:W]\n.set W, 8",
		"ldr w0, [x0, :tprel_lo12:W]\n.set W, 8", "ldr x0, [x0, :tprel_lo12:W]\n.set W, 8",
		"add x0, x0, :tlsdesc_lo12:W\n.set W, 8", "ldr x1, [x0, :tlsdesc_lo12:W]\n.set W, 8",
		"ldrb w0, [x0, :dtprel_lo12:W]\n.set W, 8", "ldr x0, [x0, :dtprel_lo12:W]\n.set W, 8",

		/* The distance between two labels is a number only the layout knows, which a group does not take. */
		"2: nop\nmovz x0, :abs_g0:.-2b"
	};
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	unsigned index;
	int status;

	/* A number under a group is written at once, without a relocation. */
	check_assembled_word("movz x0, :abs_g0:65535", 0xD29FFFE0U);
	check_assembled_word("movz x1, :abs_g1:0xffffffff", 0xD2BFFFE1U);
	check_assembled_word("movk x0, :abs_g0_nc:-1", 0xF29FFFE0U);
	check_assembled_word("movz x0, :abs_g1_nc:0x123456789", 0xD2A468A0U);
	check_assembled_word("movk x0, :abs_g2:0x123456789abc", 0xF2C24680U);
	check_assembled_word("movz x0, :abs_g3:-2", 0xD2FFFFE0U);
	check_program(later_text, later_words, 6, 0);

	/* The descriptor sequence leaves four relocations, the last on the call. */
	check_program(sequence_text, sequence_words, 4, 4);
	status = assemble_text(sequence_text, &obj, &diag);
	check_count++;
	section = text_section(&obj);
	if (status != 0 || section->relocs.count != 4) {
		check_fail(__FILE__, __LINE__, "the descriptor sequence leaves four relocations");
	} else {
		reloc = zc_vec_at(&section->relocs, 3);
		check_count++;
		if (reloc->type != ZC_R_AARCH64_TLSDESC_CALL || reloc->offset != 12 || reloc->addend != 0)
			check_fail(__FILE__, __LINE__, "the call of the descriptor carries R_AARCH64_TLSDESC_CALL");
	}
	zc_obj_free(&obj);
	check_program(inst_text, inst_words, 2, 1);
	check_program(negative_text, negative_words, 1, 0);
	check_program(pushed_text, pushed_words, 1, 1);
	check_program(twice_text, pushed_words, 1, 2);

	/* Each relocation of the sequence on the local label. */
	status = assemble_text(label_text, &obj, &diag);
	check_count++;
	section = text_section(&obj);
	if (status != 0 || section->relocs.count != 4) {
		check_fail(__FILE__, __LINE__, "the descriptor sequence on a local label leaves four relocations");
	} else {
		for (index = 0;
		     index < 4;
		     index++) {
			reloc = zc_vec_at(&section->relocs, index);
			symbol = zc_obj_symbol_at(&obj, reloc->symbol);
			check_count++;
			if (reloc->type != label_types[index] || reloc->addend != 0 || strcmp(symbol->name, "b") != 0) {
				sprintf(check_message, "relocation %u is type %lu addend %ld symbol [%.40s], expected type %lu against b", index, (unsigned long)reloc->type, (long)reloc->addend, symbol->name, (unsigned long)label_types[index]);
				check_fail(__FILE__, __LINE__, check_message);
			}
		}
	}
	zc_obj_free(&obj);

	/* What the groups, the modifiers and the directive refuse. */
	for (index = 0;
	     index < sizeof(refused) / sizeof(refused[0]);
	     index++)
		check_rejected(refused[index]);
}

/*
 * Checks that the GOT sequence on a local symbol names the symbol itself, not the section and an offset of it.
 */
static void
test_a64_enc_got_local_symbol(void)
{
	static const char text[] = ".data\nb: .word 1\n.text\n\tadrp x0, :got:b\n\tldr x0, [x0, :got_lo12:b]\n";
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	unsigned index;
	int status;

	/* The text assembles. */
	status = assemble_text(text, &obj, &diag);
	check_count++;
	if (status != 0 || diag.error_count != 0) {
		check_fail(__FILE__, __LINE__, "the GOT text did not assemble");
		zc_obj_free(&obj);
		return;
	}

	/* Both relocations name the symbol b with the addend 0. */
	section = text_section(&obj);
	check_count++;
	if (section->relocs.count != 2) {
		check_fail(__FILE__, __LINE__, "the GOT text did not leave 2 relocations");
		zc_obj_free(&obj);
		return;
	}
	for (index = 0;
	     index < 2;
	     index++) {
		reloc = zc_vec_at(&section->relocs, index);
		symbol = zc_obj_symbol_at(&obj, reloc->symbol);
		check_count++;
		if (reloc->type != ZC_R_AARCH64_ADR_GOT_PAGE + index || reloc->addend != 0 || strcmp(symbol->name, "b") != 0) {
			sprintf(check_message, "relocation %u is type %lu addend %ld symbol [%.40s], expected type %lu addend 0 symbol [b]", index, (unsigned long)reloc->type, (long)reloc->addend, symbol->name, (unsigned long)(ZC_R_AARCH64_ADR_GOT_PAGE + index));
			check_fail(__FILE__, __LINE__, check_message);
		}
	}
	zc_obj_free(&obj);
}

/*
 * Checks that the label of a branch, cbz, adr and adrp is a symbol even when its spelling is a register, a condition, a shift or a barrier option.
 */
static void
test_a64_enc_label_names(void)
{
	static const struct {
		const char *text;
		const char *name;
		uint32_t type;
	} cases[] = {
		{ "bl w16", "w16", ZC_R_AARCH64_CALL26 },
		{ "b x1", "x1", ZC_R_AARCH64_JUMP26 },
		{ "b sp", "sp", ZC_R_AARCH64_JUMP26 },
		{ "bl lo", "lo", ZC_R_AARCH64_CALL26 },
		{ "b eq", "eq", ZC_R_AARCH64_JUMP26 },
		{ "b.eq sy", "sy", ZC_R_AARCH64_CONDBR19 },
		{ "cbz x0, lsl", "lsl", ZC_R_AARCH64_CONDBR19 },
		{ "adr x0, x1", "x1", ZC_R_AARCH64_ADR_PREL_LO21 },
		{ "adrp x0, ish", "ish", ZC_R_AARCH64_ADR_PREL_PG_HI21 },
		{ "tbz x0, #1, x1", "x1", ZC_R_AARCH64_TSTBR14 },
		{ "bl W16", "W16", ZC_R_AARCH64_CALL26 },
		{ "b X0", "X0", ZC_R_AARCH64_JUMP26 },
		{ "B SP", "SP", ZC_R_AARCH64_JUMP26 },
		{ "b EQ", "EQ", ZC_R_AARCH64_JUMP26 },
		{ "B.EQ SY", "SY", ZC_R_AARCH64_CONDBR19 },
		{ "CBZ X0, LSL", "LSL", ZC_R_AARCH64_CONDBR19 },
		{ "cbz X0, X1", "X1", ZC_R_AARCH64_CONDBR19 },
		{ "adr x0, LR", "LR", ZC_R_AARCH64_ADR_PREL_LO21 },
		{ "ADRP X0, ISH", "ISH", ZC_R_AARCH64_ADR_PREL_PG_HI21 },
		{ "tbz X0, #1, X1", "X1", ZC_R_AARCH64_TSTBR14 },
		{ "ldr x0, X5", "X5", ZC_R_AARCH64_LD_PREL_LO19 },
		{ "LDR W0, LR", "LR", ZC_R_AARCH64_LD_PREL_LO19 },
		{ "ldrsw X0, SP", "SP", ZC_R_AARCH64_LD_PREL_LO19 },
		{ "prfm pldl1keep, X5", "X5", ZC_R_AARCH64_LD_PREL_LO19 },
		{ "PRFM PLDL1KEEP, LSL", "LSL", ZC_R_AARCH64_LD_PREL_LO19 }
	};
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	unsigned index;
	int status;

	for (index = 0;
	     index < sizeof(cases) / sizeof(cases[0]);
	     index++) {
		/* The text assembles to one word and one relocation. */
		status = assemble_text(cases[index].text, &obj, &diag);
		check_count++;
		if (status != 0 || diag.error_count != 0) {
			sprintf(check_message, "[%s] did not assemble", cases[index].text);
			check_fail(__FILE__, __LINE__, check_message);
			zc_obj_free(&obj);
			continue;
		}
		section = text_section(&obj);
		check_count++;
		if (section->relocs.count != 1) {
			sprintf(check_message, "[%s] left %lu relocations, expected 1", cases[index].text, (unsigned long)section->relocs.count);
			check_fail(__FILE__, __LINE__, check_message);
			zc_obj_free(&obj);
			continue;
		}

		/* The relocation is of the branch or address type and names the symbol by its spelling. */
		reloc = zc_vec_at(&section->relocs, 0);
		symbol = zc_obj_symbol_at(&obj, reloc->symbol);
		check_count++;
		if (reloc->type != cases[index].type || reloc->addend != 0 || strcmp(symbol->name, cases[index].name) != 0) {
			sprintf(check_message, "[%s] relocation is type %lu addend %ld symbol [%.40s], expected type %lu addend 0 symbol [%s]", cases[index].text, (unsigned long)reloc->type, (long)reloc->addend, symbol->name, (unsigned long)cases[index].type, cases[index].name);
			check_fail(__FILE__, __LINE__, check_message);
		}
		zc_obj_free(&obj);
	}
}

/*
 * Checks the upper case spellings: each assembles to the same .text as the
 * lower case one, and an upper case register that .set has defined is still
 * read as the register.
 */
static void
test_a64_enc_upper_case(void)
{
	static const struct {
		const char *upper;
		const char *lower;
	} pairs[] = {
		{ "MOV X0, XZR", "mov x0, xzr" },
		{ "MOV W0, WZR", "mov w0, wzr" },
		{ "STP FP, LR, [SP, #-16]!", "stp x29, x30, [sp, #-16]!" },
		{ "mov fp, sp", "mov x29, sp" },
		{ "ldr x0, [fp, #8]", "ldr x0, [x29, #8]" },
		{ "ld1 {v0.16b}, [x0], FP", "ld1 {v0.16b}, [x0], x29" },
		{ "ADD X0, X1, X2", "add x0, x1, x2" },
		{ "Add x0, x1, x2", "add x0, x1, x2" },
		{ "STR LR, [SP, #-16]!", "str lr, [sp, #-16]!" },
		{ "STR Q0, [SP, #-16]!", "str q0, [sp, #-16]!" },
		{ "add x0, x1, x2, LSL #1", "add x0, x1, x2, lsl #1" },
		{ "add x0, x1, x2, ASR 3", "add x0, x1, x2, asr 3" },
		{ "add x0, x1, w2, SXTW #2", "add x0, x1, w2, sxtw #2" },
		{ "add W0, W1, W2, UXTB #1", "add w0, w1, w2, uxtb #1" },
		{ "add x0, x1, w2, UXTW", "add x0, x1, w2, uxtw" },
		{ "ldr x0, [x1, w2, UXTW #3]", "ldr x0, [x1, w2, uxtw #3]" },
		{ "LDR X0, [X1, W2, SXTW #3]", "ldr x0, [x1, w2, sxtw #3]" },
		{ "ldr x0, [X1, X2, LSL #3]", "ldr x0, [x1, x2, lsl #3]" },
		{ "csel x0, x1, x2, EQ", "csel x0, x1, x2, eq" },
		{ "cset x0, NE", "cset x0, ne" },
		{ "ccmp x0, x1, #0, HS", "ccmp x0, x1, #0, hs" },
		{ "B.EQ 1f\n1:", "b.eq 1f\n1:" },
		{ "b.Eq 1f\n1:", "b.eq 1f\n1:" },
		{ "BNE 1f\n1:", "bne 1f\n1:" },
		{ "movi v0.4s, #1, MSL #8", "movi v0.4s, #1, msl #8" },
		{ "movi V0.2S, #1, MSL 16", "movi v0.2s, #1, msl 16" },
		{ "dmb ISH", "dmb ish" },
		{ "DSB ISHST", "dsb ishst" },
		{ "isb SY", "isb sy" },
		{ "dc CVAC, x0", "dc cvac, x0" },
		{ "dc cVaC, x0", "dc cvac, x0" },
		{ "ic IALLU", "ic iallu" },
		{ "tlbi VmAlLe1", "tlbi vmalle1" },
		{ "at S1E1R, x0", "at s1e1r, x0" },
		{ "prfm PLDL1KEEP, [x0]", "prfm pldl1keep, [x0]" },
		{ "PRFUM PSTL1STRM, [X0]", "prfum pstl1strm, [x0]" },
		{ "MRS X0, CurrentEL", "mrs x0, currentel" },
		{ "MSR DAIFSET, #2", "msr daifset, #2" },
		{ "SVC #0", "svc #0" },
		{ "RET", "ret" },
		{ "NOP", "nop" },
		{ "MOVZ X0, #1, LSL #16", "movz x0, #1, lsl #16" },
		{ "FMOV D0, #1.0", "fmov d0, #1.0" },
		{ "LDR Q1, [X0]", "ldr q1, [x0]" },
		{ "ADD V0.4S, V1.4S, V2.4S", "add v0.4s, v1.4s, v2.4s" },
		{ "ld1 {V0.16B}, [X0], X1", "ld1 {v0.16b}, [x0], x1" },
		{ "mov V0.S[1], W2", "mov v0.s[1], w2" },
		{ "CBZ W0, 1f\n1:", "cbz w0, 1f\n1:" },
		{ "add X0, X1, #1", "add x0, x1, #1" },
		{ "ADD x0, x1, #1", "add x0, x1, #1" },
		{ "add x0, x1, #1, LSL #12", "add x0, x1, #1, lsl #12" },
		{ "mov x0, XZR", "mov x0, xzr" },
		{ "ldr x0, [SP]", "ldr x0, [sp]" },
		{ "cset w0, EQ", "cset w0, eq" },
		{ "BTI C", "bti c" },
		{ "bti J", "bti j" },
		{ "bti JC", "bti jc" },
		/* Uniform arrangement letter case in a vector register list succeeds. */
		{ "ld1 { V0.16B, V1.16B }, [x0]", "ld1 { v0.16b, v1.16b }, [x0]" },
		{ "ld1 { V0.16b, v1.16b }, [x0]", "ld1 { v0.16b, v1.16b }, [x0]" },
		/* Lowercase keywords defined with .set resolve as constants outside their keyword place, and stay keywords in their own place. */
		{ ".set eq, 5\n\tmov x0, eq", "mov x0, #5" },
		{ ".set ish, 6\n\tmov x0, ish", "mov x0, #6" },
		{ ".set eq, 5\n\tccmp x0, eq, #0, ne", "ccmp x0, #5, #0, ne" },
		{ ".set lsl, 7\n\tsvc lsl", "svc #7" },
		{ ".set uxtb, 8\n\tudf uxtb", "udf #8" },
		{ ".set lsl, 7\n\ttbnz w0, lsl, 1f\n1:", "tbnz w0, #7, 1f\n1:" },
		{ ".set eq, 5\n\tcsel x0, x1, x2, eq", "csel x0, x1, x2, eq" },
		{ ".set ish, 6\n\tdmb ish", "dmb ish" },
		{ ".set lsl, 7\n\tadd x0, x1, x2, lsl #3", "add x0, x1, x2, lsl #3" },
		{ ".set uxtb, 8\n\tadd x0, x1, w2, uxtb", "add x0, x1, w2, uxtb" }
	};
	static const char *const refused[] = {
		/* A shift, an extension or msl without its amount, where LLVM reads the keyword and GNU the .set symbol. */
		".set LSL, 5\n\tmov x0, LSL", ".set UXTW, 3\n\tmov x0, UXTW", ".set LSL, 5\n\tadd x0, x1, LSL", ".set UXTB, 5\n\tadd x0, x1, UXTB",
		".set UXTB, 5\n\tcmp x0, UXTB", ".set LSL, 5\n\tmov x0, LSL+1", ".set UXTB, 5\n\tmov x0, UXTB+1", ".set UXTB, 5\n\tadd x0, x1, w2, UXTB+1",
		".set LSL, 5\n\tadd x0, x1, x2, LSL+3", ".set LSL, 5\n\tlsl x0, x1, LSL", ".set UXTB, 5\n\tccmp x0, x1, UXTB, ne", ".set MSL, 3\n\tmov x0, MSL",
		".set msl, 3\n\tmov x0, msl", ".set msl, 3\n\tadd x0, x1, msl", ".set msl, 3\n\tmovz x0, msl+1", ".set msl, 3\n\tfmov d0, msl",
		".set LSL, 8\n\tldr x0, [x1, LSL]", ".set lsl, 8\n\tldr x0, [x1, lsl]", ".set UXTB, 8\n\tldr x0, [x1, UXTB]!", ".set msl, 8\n\tldp x0, x1, [sp, msl]",
		".set uxtb, 8\n\tldr x0, [x1, uxtb+0]", ".set LSL, 1\n\tdmb LSL", ".set UXTB, 1\n\tisb UXTB", ".set msl, 1\n\tdsb msl",

		/* ip0 and ip1 so defined, which GNU as reads as the registers and LLVM as the symbols. */
		".set IP0, 8\n\tmov x0, IP0", ".set ip1, 8\n\tadd x0, x1, ip1", "IP1 = 8\n\tsub sp, sp, IP1", ".set IP0, 8\n\tldr x0, [x1, IP0]",
		".set ip0, 8\n\tstr x0, [sp, ip0]!", ".set IP0, 8\n\tldr x0, [x1], IP0", ".set IP0, 8\n\tsvc IP0",

		/* A barrier name where the barrier stands is that keyword, which no operator and no isb takes. */
		".set ISH, 5\n\tdmb ISH+1", ".set ISH, 5\n\tisb ISH", ".set EQ, 1\n\tcsel x0, x1, x2, EQ+0",

		/* bti takes its names in lower or all upper case. */
		"bti Jc", "bti jC",

		/* Mixed arrangement letter case in a vector register list is refused. */
		"ld1 { V0.16B, V1.16b }, [x0]", "ld1 { V0.16B-V2.16b }, [x0]",

		/* Unset lowercase keywords outside their keyword position remain refused. */
		"mov x0, eq", "mov x0, ish"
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
	     index < sizeof(pairs) / sizeof(pairs[0]);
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

		/* The words and the number of relocations are the same. */
		upper_text = text_section(&upper);
		lower_text = text_section(&lower);
		different = upper_text->data.length != lower_text->data.length || upper_text->relocs.count != lower_text->relocs.count;
		if (!different)
			different = memcmp(upper_text->data.data, lower_text->data.data, lower_text->data.length) != 0;
		check_count++;
		if (different) {
			sprintf(check_message, "[%s] is not the words of [%s]", pairs[index].upper, pairs[index].lower);
			check_fail(__FILE__, __LINE__, check_message);
		}
		zc_obj_free(&upper);
		zc_obj_free(&lower);
	}

	/* A register .set has defined is read as the register: ORR x0, xzr, x2 and the other forms by hand. */
	check_assembled_word(".set X2, 8\n\tmov x0, X2", 0xAA0203E0U);
	check_assembled_word("mov x0, X2\n\t.set X2, 8", 0xAA0203E0U);
	check_assembled_word("X2 = 8\n\tmov x0, X2", 0xAA0203E0U);
	check_assembled_word(".equ LR, 5\n\tmov x0, LR", 0xAA1E03E0U);
	check_assembled_word(".set X2, 8\n\tldr x0, [x1, X2]", 0xF8626820U);
	check_assembled_word(".set X2, 8\n\tadd x0, x0, X2", 0x8B020000U);
	check_assembled_word(".set Q0, 8\n\tldr Q0, [x1]", 0x3DC00020U);

	/* After '#', and in the place of an integer, the name is the symbol: ADD (immediate) and MOVZ of its value. */
	check_assembled_word(".set X2, 8\n\tadd x0, x0, #X2", 0x91002000U);
	check_assembled_word(".set EQ, 5\n\tmov x0, EQ", 0xD28000A0U);
	check_assembled_word(".set SY, 1\n\tmov x0, SY", 0xD2800020U);

	/* Before an operator an upper case word is the symbol: MOVZ, ADD (immediate) and LDR (unsigned offset) of the sums. */
	check_assembled_word(".set EQ, 3\n\tmov x0, EQ-1", 0xD2800040U);
	check_assembled_word(".set X2, 8\n\tmov x0, X2-1", 0xD28000E0U);
	check_assembled_word(".set X2, 8\n\tadd x0, x1, X2!=8", 0x91000020U);
	check_assembled_word(".set X2, 8\n\tldr x0, [x1, X2+8]", 0xF9400820U);

	/* fp is x29 like the others; ip0 and ip1 are the symbols after '#' and as the number of movz. */
	check_assembled_word(".equ FP, 16\n\tadd x0, sp, FP", 0x8B3D63E0U);
	check_assembled_word(".equ FP, 16\n\tsub sp, sp, FP", 0xCB3D63FFU);
	check_assembled_word("FP = 16\n\tldr x0, [sp, FP]", 0xF87D6BE0U);
	check_assembled_word(".set fp, 8\n\tmov x0, fp", 0xAA1D03E0U);
	check_assembled_word(".set IP0, 8\n\tadd x0, x0, #IP0", 0x91002000U);
	check_assembled_word(".set IP0, 8\n\tmovz x0, IP0", 0xD2800100U);

	/* Where the keyword stands, .set of its name changes nothing: conditions, barrier options and msl. */
	check_assembled_word(".set EQ, 1\n\tcsel x0, x1, x2, EQ", 0x9A820020U);
	check_assembled_word(".set eq, 1\n\tcsel x0, x1, x2, eq", 0x9A820020U);
	check_assembled_word(".set EQ, 1\n\tcset w0, EQ", 0x1A9F17E0U);
	check_assembled_word(".set EQ, 5\n\tccmp x0, x1, #0, EQ", 0xFA410000U);
	check_assembled_word(".set ISH, 5\n\tdmb ISH", 0xD5033BBFU);
	check_assembled_word(".equ ISH, 5\n\tdsb ISH", 0xD5033B9FU);
	check_assembled_word("ISH = 5\n\tdmb ISH", 0xD5033BBFU);
	check_assembled_word(".set ish, 5\n\tdmb ish", 0xD5033BBFU);
	check_assembled_word(".set SY, 0\n\tisb SY", 0xD5033FDFU);
	check_assembled_word(".set SY, 0\n\tdmb SY", 0xD5033FBFU);
	check_assembled_word(".set OSH, 0\n\tdmb OSH", 0xD50333BFU);
	check_assembled_word(".set MSL, 3\n\tmovi v0.4s, #1, MSL #8", 0x4F00C420U);
	check_assembled_word(".set msl, 3\n\tmovi v0.4s, #1, msl #8", 0x4F00C420U);
	check_assembled_word(".set C, 5\n\tbti C", 0xD503245FU);

	/* So it is for a shift or an extension with its amount, and for an extension after its register. */
	check_assembled_word(".set LSL, 5\n\tadd x0, x1, x2, LSL #3", 0x8B020C20U);
	check_assembled_word(".set LSL, 5\n\tadd x0, x1, x2, LSL 3", 0x8B020C20U);
	check_assembled_word(".set LSL, 5\n\tadd x0, x1, #1, LSL #12", 0x91400420U);
	check_assembled_word(".set LSL, 5\n\tmovz x0, #1, LSL #16", 0xD2A00020U);
	check_assembled_word(".set UXTB, 5\n\tadd x0, x1, w2, UXTB", 0x8B220020U);
	check_assembled_word(".set UXTB, 5\n\tcmp x0, w1, UXTB", 0xEB21001FU);
	check_assembled_word(".set SXTW, 5\n\tadd x0, x1, w2, SXTW #2", 0x8B22C820U);

	/* Where a number alone is taken, and after a bracket or '#', the words are symbols. */
	check_assembled_word(".set LSL, 5\n\tsvc LSL", 0xD40000A1U);
	check_assembled_word(".set UXTB, 1\n\thint UXTB", 0xD503203FU);
	check_assembled_word(".set LSL, 3\n\tclrex LSL", 0xD503335FU);
	check_assembled_word(".set LSL, 3\n1:\ttbz x0, LSL, 1b", 0x36180000U);
	check_assembled_word(".set msl, 8\n\tudf msl", 0x00000008U);
	check_assembled_word(".set LSL, 8\n\tldr x0, [x1], LSL", 0xF8408420U);
	check_assembled_word(".set LSL, 8\n\tldr x0, [x1, #LSL]", 0xF9400420U);
	check_assembled_word(".set EQ, 8\n\tldr x0, [x1, EQ]", 0xF9400420U);

	for (index = 0;
	     index < sizeof(refused) / sizeof(refused[0]);
	     index++)
		check_rejected(refused[index]);
}

/*
 * Checks the refusals: every text of the list of refused sentences is an error, and no sentence assembled with an error is also reported as a success.
 */
static void
test_a64_enc_errors(void)
{
	static const char *const tokens[] = {
		"add", "ldr", "str", "mov", "b.eq", "bl", "cbz", "ret", "x0", "x1", "w2", "sp", "xzr", "d3", "q4", "#1", "#-1", "#4096", "#0x1234", "foo", "1f", "1b",
		",", ",", ",", "[", "]", "!", ":lo12:", ":got:", "lsl", "lsr", "#12", "#3", "eq", "ish", "tpidr_el0", "+", "-", "(", ")", ":", "#", "@plt", "//"
	};
	char text[TEXT_SIZE];
	struct zc_obj obj;
	struct zc_diag diag;
	struct a64_encoded encoded;
	struct a64_asm_inst inst;
	const char *message;
	uint32_t state;
	unsigned count;
	unsigned token;
	unsigned index;
	int status;

	/* Every sentence of the list is refused. */
	for (index = 0;
	     index < sizeof(rejected_texts) / sizeof(rejected_texts[0]);
	     index++)
		check_rejected(rejected_texts[index]);

	/* An instruction with no operands and an unknown mnemonic are refused with a message by the encoder itself. */
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = "foo";
	message = NULL;
	status = a64_encode(&inst, &encoded, &message);
	CHECK(status != 0 && message != NULL);
	inst.mnemonic = "add";
	message = NULL;
	status = a64_encode(&inst, &encoded, &message);
	CHECK(status != 0 && message != NULL);
	inst.mnemonic = "b.zz";
	message = NULL;
	status = a64_encode(&inst, &encoded, &message);
	CHECK(status != 0 && message != NULL);
	inst.mnemonic = "nop";
	message = NULL;
	status = a64_encode(&inst, &encoded, &message);
	CHECK(status == 0 && encoded.word == 0xD503201FU && encoded.fixup_count == 0);

	/* Sentences made of random pieces never crash the assembler, and whether it succeeded agrees with whether it reported an error. */
	state = 12345;
	for (index = 0;
	     index < 3000;
	     index++) {
		text[0] = '\0';
		state = state * 1664525U + 1013904223U;
		count = 1 + (state >> 16) % 8;
		for (token = 0;
		     token < count;
		     token++) {
			state = state * 1664525U + 1013904223U;
			if (token == 0)
				strcat(text, tokens[(state >> 16) % 8]);
			else
				strcat(text, tokens[(state >> 16) % (sizeof(tokens) / sizeof(tokens[0]))]);
			strcat(text, " ");
		}
		strcat(text, "\n");
		status = assemble_text(text, &obj, &diag);
		check_count++;
		if ((status == 0) != (diag.error_count == 0)) {
			sprintf(check_message, "[%.300s] reported status %d with %lu errors", text, status, (unsigned long)diag.error_count);
			check_fail(__FILE__, __LINE__, check_message);
		}
		zc_obj_free(&obj);
	}
}

/*
 * The operations of dc and ic and the field the SYS word holds for each, worked out from the SYS encoding (op1 at 18:16, CRn at 15:12, CRm at 11:8, op2 at 7:5, so the field at 18:5 is op1<<11 | CRn<<7 | CRm<<3 | op2).
 */
static const struct {
	const char *name;
	unsigned value;
} sysop_table[] = {
	{ "civac", (3U << 11) | (7U << 7) | (14U << 3) | 1U },
	{ "cvac", (3U << 11) | (7U << 7) | (10U << 3) | 1U },
	{ "cvau", (3U << 11) | (7U << 7) | (11U << 3) | 1U },
	{ "zva", (3U << 11) | (7U << 7) | (4U << 3) | 1U },
	{ "ivau", (3U << 11) | (7U << 7) | (5U << 3) | 1U }
};

/*
 * What one operand of a shape of instruction is: the shapes below are lists of these.
 */
enum shape_operand {
	SO_END,
	SO_X, SO_W, SO_XSP, SO_WSP,			/* a general register: 31 is the zero register, or the stack pointer for SP */
	SO_S, SO_D, SO_Q,				/* a floating-point register of one size */
	SO_IMM12, SO_LSL12,				/* an immediate of 12 bits, and the shift of 0 or 12 that may follow it */
	SO_IMM16, SO_HW64, SO_HW32,			/* an immediate of 16 bits, and the shift of a wide move */
	SO_BIT64, SO_BIT32,				/* a bitmask immediate */
	SO_SHIFT64, SO_SHIFT32,				/* the shift of a shifted register that may follow it */
	SO_AMT64, SO_AMT32, SO_AMT64Z, SO_AMT32Z,	/* a shift amount, from 1 or from 0 */
	SO_UOFF0, SO_UOFF1, SO_UOFF2, SO_UOFF3, SO_UOFF4,	/* [base, #unsigned offset scaled by 1 << n] */
	SO_SOFF9, SO_PRE9, SO_POST9,			/* [base, #signed 9 bits], the same with write-back before and after */
	SO_PAIR2, SO_PAIR3, SO_PAIR4,			/* [base, #signed 7 bits scaled by 1 << n] */
	SO_PREPAIR2, SO_PREPAIR3, SO_PREPAIR4,
	SO_POSTPAIR2, SO_POSTPAIR3, SO_POSTPAIR4,
	SO_REG0, SO_REG1, SO_REG2, SO_REG3, SO_REG4,	/* [base, index{, lsl #n}] */
	SO_BASE,					/* [base] */
	SO_COND, SO_TGT26, SO_TGT19, SO_TGTADR, SO_TGTPAGE,
	SO_IMM16SVC, SO_SYSREG, SO_BARRIER, SO_HINT, SO_SYSOPDC, SO_SYSOPIC,
	SO_BARRIERNAME					/* a barrier option that has a name: not CRm 0 or 4, which are other instructions of DSB's encoding */
};

/*
 * One shape of instruction: a mnemonic and the kinds of its operands, from which random instructions are made.
 */
struct shape {
	const char *mnemonic;
	enum shape_operand operands[6];
};

/*
 * The shapes of the instructions the encoder writes.
 */
static const struct shape shapes[] = {
	{ "add", { SO_XSP, SO_XSP, SO_IMM12, SO_LSL12, SO_END } },
	{ "add", { SO_X, SO_X, SO_X, SO_SHIFT64, SO_END } },
	{ "sub", { SO_XSP, SO_XSP, SO_IMM12, SO_LSL12, SO_END } },
	{ "sub", { SO_X, SO_X, SO_X, SO_SHIFT64, SO_END } },
	{ "cmp", { SO_XSP, SO_IMM12, SO_LSL12, SO_END } },
	{ "cmp", { SO_X, SO_X, SO_SHIFT64, SO_END } },
	{ "cmn", { SO_XSP, SO_IMM12, SO_LSL12, SO_END } },
	{ "cmn", { SO_X, SO_X, SO_SHIFT64, SO_END } },
	{ "tst", { SO_X, SO_BIT64, SO_END } },
	{ "tst", { SO_X, SO_X, SO_SHIFT64, SO_END } },
	{ "and", { SO_XSP, SO_X, SO_BIT64, SO_END } },
	{ "and", { SO_X, SO_X, SO_X, SO_SHIFT64, SO_END } },
	{ "orr", { SO_XSP, SO_X, SO_BIT64, SO_END } },
	{ "orr", { SO_X, SO_X, SO_X, SO_SHIFT64, SO_END } },
	{ "eor", { SO_XSP, SO_X, SO_BIT64, SO_END } },
	{ "eor", { SO_X, SO_X, SO_X, SO_SHIFT64, SO_END } },
	{ "mov", { SO_X, SO_X, SO_END } },
	{ "mov", { SO_XSP, SO_XSP, SO_END } },
	{ "mvn", { SO_X, SO_X, SO_SHIFT64, SO_END } },
	{ "neg", { SO_X, SO_X, SO_SHIFT64, SO_END } },
	{ "mul", { SO_X, SO_X, SO_X, SO_END } },
	{ "sdiv", { SO_X, SO_X, SO_X, SO_END } },
	{ "udiv", { SO_X, SO_X, SO_X, SO_END } },
	{ "lsl", { SO_X, SO_X, SO_X, SO_END } },
	{ "lsr", { SO_X, SO_X, SO_X, SO_END } },
	{ "asr", { SO_X, SO_X, SO_X, SO_END } },
	{ "lsl", { SO_X, SO_X, SO_AMT64, SO_END } },
	{ "lsr", { SO_X, SO_X, SO_AMT64Z, SO_END } },
	{ "asr", { SO_X, SO_X, SO_AMT64Z, SO_END } },
	{ "rev", { SO_X, SO_X, SO_END } },
	{ "rev16", { SO_X, SO_X, SO_END } },
	{ "cset", { SO_X, SO_COND, SO_END } },
	{ "movz", { SO_X, SO_IMM16, SO_HW64, SO_END } },
	{ "movk", { SO_X, SO_IMM16, SO_HW64, SO_END } },
	{ "movn", { SO_X, SO_IMM16, SO_HW64, SO_END } },
	{ "add", { SO_WSP, SO_WSP, SO_IMM12, SO_LSL12, SO_END } },
	{ "add", { SO_W, SO_W, SO_W, SO_SHIFT32, SO_END } },
	{ "sub", { SO_WSP, SO_WSP, SO_IMM12, SO_LSL12, SO_END } },
	{ "sub", { SO_W, SO_W, SO_W, SO_SHIFT32, SO_END } },
	{ "cmp", { SO_WSP, SO_IMM12, SO_LSL12, SO_END } },
	{ "cmp", { SO_W, SO_W, SO_SHIFT32, SO_END } },
	{ "cmn", { SO_WSP, SO_IMM12, SO_LSL12, SO_END } },
	{ "cmn", { SO_W, SO_W, SO_SHIFT32, SO_END } },
	{ "tst", { SO_W, SO_BIT32, SO_END } },
	{ "tst", { SO_W, SO_W, SO_SHIFT32, SO_END } },
	{ "and", { SO_WSP, SO_W, SO_BIT32, SO_END } },
	{ "and", { SO_W, SO_W, SO_W, SO_SHIFT32, SO_END } },
	{ "orr", { SO_WSP, SO_W, SO_BIT32, SO_END } },
	{ "orr", { SO_W, SO_W, SO_W, SO_SHIFT32, SO_END } },
	{ "eor", { SO_WSP, SO_W, SO_BIT32, SO_END } },
	{ "eor", { SO_W, SO_W, SO_W, SO_SHIFT32, SO_END } },
	{ "mov", { SO_W, SO_W, SO_END } },
	{ "mov", { SO_WSP, SO_WSP, SO_END } },
	{ "mvn", { SO_W, SO_W, SO_SHIFT32, SO_END } },
	{ "neg", { SO_W, SO_W, SO_SHIFT32, SO_END } },
	{ "mul", { SO_W, SO_W, SO_W, SO_END } },
	{ "sdiv", { SO_W, SO_W, SO_W, SO_END } },
	{ "udiv", { SO_W, SO_W, SO_W, SO_END } },
	{ "lsl", { SO_W, SO_W, SO_W, SO_END } },
	{ "lsr", { SO_W, SO_W, SO_W, SO_END } },
	{ "asr", { SO_W, SO_W, SO_W, SO_END } },
	{ "lsl", { SO_W, SO_W, SO_AMT32, SO_END } },
	{ "lsr", { SO_W, SO_W, SO_AMT32Z, SO_END } },
	{ "asr", { SO_W, SO_W, SO_AMT32Z, SO_END } },
	{ "rev", { SO_W, SO_W, SO_END } },
	{ "rev16", { SO_W, SO_W, SO_END } },
	{ "cset", { SO_W, SO_COND, SO_END } },
	{ "movz", { SO_W, SO_IMM16, SO_HW32, SO_END } },
	{ "movk", { SO_W, SO_IMM16, SO_HW32, SO_END } },
	{ "movn", { SO_W, SO_IMM16, SO_HW32, SO_END } },
	{ "add", { SO_XSP, SO_XSP, SO_X, SO_END } },
	{ "sub", { SO_XSP, SO_XSP, SO_X, SO_END } },
	{ "sxtb", { SO_X, SO_W, SO_END } },
	{ "sxtb", { SO_W, SO_W, SO_END } },
	{ "sxth", { SO_X, SO_W, SO_END } },
	{ "sxth", { SO_W, SO_W, SO_END } },
	{ "sxtw", { SO_X, SO_W, SO_END } },
	{ "uxtb", { SO_W, SO_W, SO_END } },
	{ "uxth", { SO_W, SO_W, SO_END } },
	{ "ldr", { SO_X, SO_UOFF3, SO_END } },
	{ "ldr", { SO_X, SO_PRE9, SO_END } },
	{ "ldr", { SO_X, SO_POST9, SO_END } },
	{ "ldr", { SO_X, SO_REG3, SO_END } },
	{ "str", { SO_X, SO_UOFF3, SO_END } },
	{ "str", { SO_X, SO_PRE9, SO_END } },
	{ "str", { SO_X, SO_POST9, SO_END } },
	{ "str", { SO_X, SO_REG3, SO_END } },
	{ "ldur", { SO_X, SO_SOFF9, SO_END } },
	{ "stur", { SO_X, SO_SOFF9, SO_END } },
	{ "ldp", { SO_X, SO_X, SO_PAIR3, SO_END } },
	{ "ldp", { SO_X, SO_X, SO_PREPAIR3, SO_END } },
	{ "ldp", { SO_X, SO_X, SO_POSTPAIR3, SO_END } },
	{ "stp", { SO_X, SO_X, SO_PAIR3, SO_END } },
	{ "stp", { SO_X, SO_X, SO_PREPAIR3, SO_END } },
	{ "stp", { SO_X, SO_X, SO_POSTPAIR3, SO_END } },
	{ "ldr", { SO_W, SO_UOFF2, SO_END } },
	{ "ldr", { SO_W, SO_PRE9, SO_END } },
	{ "ldr", { SO_W, SO_POST9, SO_END } },
	{ "ldr", { SO_W, SO_REG2, SO_END } },
	{ "str", { SO_W, SO_UOFF2, SO_END } },
	{ "str", { SO_W, SO_PRE9, SO_END } },
	{ "str", { SO_W, SO_POST9, SO_END } },
	{ "str", { SO_W, SO_REG2, SO_END } },
	{ "ldur", { SO_W, SO_SOFF9, SO_END } },
	{ "stur", { SO_W, SO_SOFF9, SO_END } },
	{ "ldp", { SO_W, SO_W, SO_PAIR2, SO_END } },
	{ "ldp", { SO_W, SO_W, SO_PREPAIR2, SO_END } },
	{ "ldp", { SO_W, SO_W, SO_POSTPAIR2, SO_END } },
	{ "stp", { SO_W, SO_W, SO_PAIR2, SO_END } },
	{ "stp", { SO_W, SO_W, SO_PREPAIR2, SO_END } },
	{ "stp", { SO_W, SO_W, SO_POSTPAIR2, SO_END } },
	{ "ldr", { SO_S, SO_UOFF2, SO_END } },
	{ "ldr", { SO_S, SO_PRE9, SO_END } },
	{ "ldr", { SO_S, SO_POST9, SO_END } },
	{ "ldr", { SO_S, SO_REG2, SO_END } },
	{ "str", { SO_S, SO_UOFF2, SO_END } },
	{ "str", { SO_S, SO_PRE9, SO_END } },
	{ "str", { SO_S, SO_POST9, SO_END } },
	{ "str", { SO_S, SO_REG2, SO_END } },
	{ "ldur", { SO_S, SO_SOFF9, SO_END } },
	{ "stur", { SO_S, SO_SOFF9, SO_END } },
	{ "ldp", { SO_S, SO_S, SO_PAIR2, SO_END } },
	{ "ldp", { SO_S, SO_S, SO_PREPAIR2, SO_END } },
	{ "ldp", { SO_S, SO_S, SO_POSTPAIR2, SO_END } },
	{ "stp", { SO_S, SO_S, SO_PAIR2, SO_END } },
	{ "stp", { SO_S, SO_S, SO_PREPAIR2, SO_END } },
	{ "stp", { SO_S, SO_S, SO_POSTPAIR2, SO_END } },
	{ "ldr", { SO_D, SO_UOFF3, SO_END } },
	{ "ldr", { SO_D, SO_PRE9, SO_END } },
	{ "ldr", { SO_D, SO_POST9, SO_END } },
	{ "ldr", { SO_D, SO_REG3, SO_END } },
	{ "str", { SO_D, SO_UOFF3, SO_END } },
	{ "str", { SO_D, SO_PRE9, SO_END } },
	{ "str", { SO_D, SO_POST9, SO_END } },
	{ "str", { SO_D, SO_REG3, SO_END } },
	{ "ldur", { SO_D, SO_SOFF9, SO_END } },
	{ "stur", { SO_D, SO_SOFF9, SO_END } },
	{ "ldp", { SO_D, SO_D, SO_PAIR3, SO_END } },
	{ "ldp", { SO_D, SO_D, SO_PREPAIR3, SO_END } },
	{ "ldp", { SO_D, SO_D, SO_POSTPAIR3, SO_END } },
	{ "stp", { SO_D, SO_D, SO_PAIR3, SO_END } },
	{ "stp", { SO_D, SO_D, SO_PREPAIR3, SO_END } },
	{ "stp", { SO_D, SO_D, SO_POSTPAIR3, SO_END } },
	{ "ldr", { SO_Q, SO_UOFF4, SO_END } },
	{ "ldr", { SO_Q, SO_PRE9, SO_END } },
	{ "ldr", { SO_Q, SO_POST9, SO_END } },
	{ "ldr", { SO_Q, SO_REG4, SO_END } },
	{ "str", { SO_Q, SO_UOFF4, SO_END } },
	{ "str", { SO_Q, SO_PRE9, SO_END } },
	{ "str", { SO_Q, SO_POST9, SO_END } },
	{ "str", { SO_Q, SO_REG4, SO_END } },
	{ "ldur", { SO_Q, SO_SOFF9, SO_END } },
	{ "stur", { SO_Q, SO_SOFF9, SO_END } },
	{ "ldp", { SO_Q, SO_Q, SO_PAIR4, SO_END } },
	{ "ldp", { SO_Q, SO_Q, SO_PREPAIR4, SO_END } },
	{ "ldp", { SO_Q, SO_Q, SO_POSTPAIR4, SO_END } },
	{ "stp", { SO_Q, SO_Q, SO_PAIR4, SO_END } },
	{ "stp", { SO_Q, SO_Q, SO_PREPAIR4, SO_END } },
	{ "stp", { SO_Q, SO_Q, SO_POSTPAIR4, SO_END } },
	{ "ldrb", { SO_W, SO_UOFF0, SO_END } },
	{ "ldrb", { SO_W, SO_PRE9, SO_END } },
	{ "ldrb", { SO_W, SO_POST9, SO_END } },
	{ "ldrb", { SO_W, SO_REG0, SO_END } },
	{ "strb", { SO_W, SO_UOFF0, SO_END } },
	{ "strb", { SO_W, SO_PRE9, SO_END } },
	{ "strb", { SO_W, SO_POST9, SO_END } },
	{ "strb", { SO_W, SO_REG0, SO_END } },
	{ "ldrh", { SO_W, SO_UOFF1, SO_END } },
	{ "ldrh", { SO_W, SO_PRE9, SO_END } },
	{ "ldrh", { SO_W, SO_POST9, SO_END } },
	{ "ldrh", { SO_W, SO_REG1, SO_END } },
	{ "strh", { SO_W, SO_UOFF1, SO_END } },
	{ "strh", { SO_W, SO_PRE9, SO_END } },
	{ "strh", { SO_W, SO_POST9, SO_END } },
	{ "strh", { SO_W, SO_REG1, SO_END } },
	{ "ldurb", { SO_W, SO_SOFF9, SO_END } },
	{ "sturb", { SO_W, SO_SOFF9, SO_END } },
	{ "ldurh", { SO_W, SO_SOFF9, SO_END } },
	{ "sturh", { SO_W, SO_SOFF9, SO_END } },
	{ "ldrsw", { SO_X, SO_UOFF2, SO_END } },
	{ "ldrsw", { SO_X, SO_PRE9, SO_END } },
	{ "ldrsw", { SO_X, SO_POST9, SO_END } },
	{ "ldrsw", { SO_X, SO_REG2, SO_END } },
	{ "ldursw", { SO_X, SO_SOFF9, SO_END } },
	{ "ldar", { SO_X, SO_BASE, SO_END } },
	{ "ldar", { SO_W, SO_BASE, SO_END } },
	{ "stlr", { SO_X, SO_BASE, SO_END } },
	{ "stlr", { SO_W, SO_BASE, SO_END } },
	{ "ldaxr", { SO_X, SO_BASE, SO_END } },
	{ "ldaxr", { SO_W, SO_BASE, SO_END } },
	{ "ldarb", { SO_W, SO_BASE, SO_END } },
	{ "ldarh", { SO_W, SO_BASE, SO_END } },
	{ "stlrb", { SO_W, SO_BASE, SO_END } },
	{ "stlrh", { SO_W, SO_BASE, SO_END } },
	{ "ldaxrb", { SO_W, SO_BASE, SO_END } },
	{ "ldaxrh", { SO_W, SO_BASE, SO_END } },
	{ "stlxr", { SO_W, SO_X, SO_BASE, SO_END } },
	{ "stlxr", { SO_W, SO_W, SO_BASE, SO_END } },
	{ "stlxrb", { SO_W, SO_W, SO_BASE, SO_END } },
	{ "stlxrh", { SO_W, SO_W, SO_BASE, SO_END } },
	{ "b", { SO_TGT26, SO_END } },
	{ "bl", { SO_TGT26, SO_END } },
	{ "b.eq", { SO_TGT19, SO_END } },
	{ "b.ne", { SO_TGT19, SO_END } },
	{ "b.hs", { SO_TGT19, SO_END } },
	{ "b.lo", { SO_TGT19, SO_END } },
	{ "b.mi", { SO_TGT19, SO_END } },
	{ "b.pl", { SO_TGT19, SO_END } },
	{ "b.vs", { SO_TGT19, SO_END } },
	{ "b.vc", { SO_TGT19, SO_END } },
	{ "b.hi", { SO_TGT19, SO_END } },
	{ "b.ls", { SO_TGT19, SO_END } },
	{ "b.ge", { SO_TGT19, SO_END } },
	{ "b.lt", { SO_TGT19, SO_END } },
	{ "b.gt", { SO_TGT19, SO_END } },
	{ "b.le", { SO_TGT19, SO_END } },
	{ "b.al", { SO_TGT19, SO_END } },
	{ "cbz", { SO_X, SO_TGT19, SO_END } },
	{ "cbz", { SO_W, SO_TGT19, SO_END } },
	{ "cbnz", { SO_X, SO_TGT19, SO_END } },
	{ "cbnz", { SO_W, SO_TGT19, SO_END } },
	{ "br", { SO_X, SO_END } },
	{ "blr", { SO_X, SO_END } },
	{ "ret", { SO_X, SO_END } },
	{ "ret", { SO_END } },
	{ "adr", { SO_X, SO_TGTADR, SO_END } },
	{ "adrp", { SO_X, SO_TGTPAGE, SO_END } },
	{ "svc", { SO_IMM16SVC, SO_END } },
	{ "brk", { SO_IMM16SVC, SO_END } },
	{ "nop", { SO_END } },
	{ "wfe", { SO_END } },
	{ "clrex", { SO_END } },
	{ "mrs", { SO_X, SO_SYSREG, SO_END } },
	{ "dmb", { SO_BARRIER, SO_END } },
	{ "msr", { SO_SYSREG, SO_X, SO_END } },
	{ "dsb", { SO_BARRIERNAME, SO_END } },
	{ "isb", { SO_END } },
	{ "yield", { SO_END } },
	{ "wfi", { SO_END } },
	{ "sev", { SO_END } },
	{ "sevl", { SO_END } },
	{ "hint", { SO_HINT, SO_END } },
	{ "dc", { SO_SYSOPDC, SO_X, SO_END } },
	{ "ic", { SO_SYSOPIC, SO_X, SO_END } },
	{ "fmov", { SO_S, SO_S, SO_END } },
	{ "fneg", { SO_S, SO_S, SO_END } },
	{ "fcmp", { SO_S, SO_S, SO_END } },
	{ "fadd", { SO_S, SO_S, SO_S, SO_END } },
	{ "fsub", { SO_S, SO_S, SO_S, SO_END } },
	{ "fmul", { SO_S, SO_S, SO_S, SO_END } },
	{ "fdiv", { SO_S, SO_S, SO_S, SO_END } },
	{ "scvtf", { SO_S, SO_W, SO_END } },
	{ "scvtf", { SO_S, SO_X, SO_END } },
	{ "ucvtf", { SO_S, SO_W, SO_END } },
	{ "ucvtf", { SO_S, SO_X, SO_END } },
	{ "fcvtzs", { SO_W, SO_S, SO_END } },
	{ "fcvtzs", { SO_X, SO_S, SO_END } },
	{ "fcvtzu", { SO_W, SO_S, SO_END } },
	{ "fcvtzu", { SO_X, SO_S, SO_END } },
	{ "fmov", { SO_D, SO_D, SO_END } },
	{ "fneg", { SO_D, SO_D, SO_END } },
	{ "fcmp", { SO_D, SO_D, SO_END } },
	{ "fadd", { SO_D, SO_D, SO_D, SO_END } },
	{ "fsub", { SO_D, SO_D, SO_D, SO_END } },
	{ "fmul", { SO_D, SO_D, SO_D, SO_END } },
	{ "fdiv", { SO_D, SO_D, SO_D, SO_END } },
	{ "scvtf", { SO_D, SO_W, SO_END } },
	{ "scvtf", { SO_D, SO_X, SO_END } },
	{ "ucvtf", { SO_D, SO_W, SO_END } },
	{ "ucvtf", { SO_D, SO_X, SO_END } },
	{ "fcvtzs", { SO_W, SO_D, SO_END } },
	{ "fcvtzs", { SO_X, SO_D, SO_END } },
	{ "fcvtzu", { SO_W, SO_D, SO_END } },
	{ "fcvtzu", { SO_X, SO_D, SO_END } },
	{ "fmov", { SO_S, SO_W, SO_END } },
	{ "fmov", { SO_W, SO_S, SO_END } },
	{ "fmov", { SO_D, SO_X, SO_END } },
	{ "fmov", { SO_X, SO_D, SO_END } },
	{ "fcvt", { SO_D, SO_S, SO_END } },
	{ "fcvt", { SO_S, SO_D, SO_END } },
};

/*
 * The state of the generator of the round-trip test, a linear congruential generator seeded with a constant so every run is the same.
 */
static uint32_t random_state;

static uint32_t next_random(void);
static cg_reg random_general(unsigned number, int stack_pointer);
static void make_bitmask(struct a64_asm_operand *operand, unsigned width);
static void make_shape_operand(enum shape_operand kind, struct a64_asm_inst *inst);
static struct a64_asm_operand *append_operand(struct a64_asm_inst *inst);
static int operands_equal(const struct a64_asm_operand *left, const struct a64_asm_operand *right);
static void format_instruction(const struct a64dec_inst *decoded, char *out);
static void format_operand(const struct a64_asm_operand *operand, char *out);
static int is_overlap_message(const char *message);

/*
 * Returns the next 32 random bits.
 */
static uint32_t
next_random(void)
{
	/* The multiplier and the increment of a well known generator; the upper bits are the better ones. */
	random_state = random_state * 1664525U + 1013904223U;
	return random_state ^ (random_state >> 15);
}

/*
 * Returns the register id of a general register number, number 31 being the stack pointer or the zero register.
 */
static cg_reg
random_general(
	unsigned number,
	int stack_pointer)
{
	/* 31 is the stack pointer where the instruction names it, and the zero register elsewhere. */
	if (number == 31) {
		if (stack_pointer)
			return A64_SP;
		return A64_XZR;
	}

	/* X0..X30. */
	return A64_X0 + number;
}

/*
 * Makes a bitmask immediate by the definition: a run of ones, rotated right, repeated to fill the register.
 */
static void
make_bitmask(
	struct a64_asm_operand *operand,
	unsigned width)
{
	uint64_t element;
	uint64_t mask;
	uint64_t value;
	unsigned size;
	unsigned count;
	unsigned rotation;
	unsigned shift;
	unsigned log;

	/* The element is 2, 4, 8, 16, 32 or (for a 64-bit register) 64 bits. */
	log = 1 + next_random() % (width == 64 ? 6 : 5);
	size = 1U << log;
	count = 1 + next_random() % (size - 1);
	rotation = next_random() % size;

	/* A run of count ones turned right by the rotation within the element. */
	mask = ~(uint64_t)0;
	if (size < 64)
		mask = ((uint64_t)1 << size) - 1;
	element = ((uint64_t)1 << count) - 1;
	if (rotation != 0)
		element = ((element >> rotation) | (element << (size - rotation))) & mask;

	/* The element repeated over the register. */
	value = 0;
	for (shift = 0;
	     shift < width;
	     shift += size)
		value |= element << shift;
	memset(operand, 0, sizeof(*operand));
	operand->kind = A64_OPD_IMM;
	operand->expr.is_constant = 1;
	operand->expr.value = (int64_t)value;
}

/*
 * Appends an empty operand to an instruction and returns it.
 */
static struct a64_asm_operand *
append_operand(
	struct a64_asm_inst *inst)
{
	struct a64_asm_operand *operand;

	/* The next free place of the operand array. */
	operand = &inst->op[inst->operand_count];
	memset(operand, 0, sizeof(*operand));
	inst->operand_count++;
	return operand;
}

/*
 * Appends the operands of one kind with random values to an instruction.
 */
static void
make_shape_operand(
	enum shape_operand kind,
	struct a64_asm_inst *inst)
{
	struct a64_asm_operand *operand;
	struct a64_asm_operand *shift;
	unsigned number;
	unsigned scale;
	unsigned width;
	int stack_pointer;
	int64_t value;

	/* The register number or the value is chosen first, the operand's form by the kind. */
	number = next_random() % 32;
	operand = append_operand(inst);
	switch (kind) {
	case SO_X:
	case SO_XSP:
	case SO_W:
	case SO_WSP:
		stack_pointer = kind == SO_XSP || kind == SO_WSP;
		operand->kind = A64_OPD_REG;
		operand->reg = random_general(number, stack_pointer);
		operand->size = (kind == SO_X || kind == SO_XSP) ? 8 : 4;
		break;

	case SO_S:
	case SO_D:
	case SO_Q:
		operand->kind = A64_OPD_REG;
		operand->reg = A64_V0 + number;
		operand->is_fp = 1;
		operand->size = kind == SO_S ? 4 : (kind == SO_D ? 8 : 16);
		break;

	case SO_IMM12:
		*operand = make_immediate(next_random() % 4096);
		break;

	case SO_LSL12:
		/* An optional "lsl #12" turns the previous immediate into a shifted one; without it the operand is not added. */
		inst->operand_count--;
		if ((next_random() & 1) != 0) {
			shift = append_operand(inst);
			shift->kind = A64_OPD_SHIFT;
			shift->shift_amount = 12;
		}
		break;

	case SO_IMM16:
		*operand = make_immediate(next_random() % 65536);
		break;

	case SO_HW64:
	case SO_HW32:
		/* An optional "lsl #16n" after the 16-bit immediate. */
		inst->operand_count--;
		number = next_random() % (kind == SO_HW64 ? 4 : 2);
		if (number != 0) {
			shift = append_operand(inst);
			shift->kind = A64_OPD_SHIFT;
			shift->shift_amount = 16 * number;
		}
		break;

	case SO_BIT64:
		make_bitmask(operand, 64);
		break;

	case SO_BIT32:
		make_bitmask(operand, 32);
		break;

	case SO_SHIFT64:
	case SO_SHIFT32:
		/* An optional shift of a shifted register: the type, and an amount below the register size; "lsl #0" is the same as none. */
		inst->operand_count--;
		width = kind == SO_SHIFT64 ? 64 : 32;
		number = next_random() % 3;
		value = next_random() % width;
		if (number != 0 || value != 0) {
			shift = append_operand(inst);
			shift->kind = A64_OPD_SHIFT;
			shift->shift_type = number;
			shift->shift_amount = (unsigned)value;
		}
		break;

	case SO_AMT64:
		*operand = make_immediate(1 + next_random() % 63);
		break;

	case SO_AMT32:
		*operand = make_immediate(1 + next_random() % 31);
		break;

	case SO_AMT64Z:
		*operand = make_immediate(next_random() % 64);
		break;

	case SO_AMT32Z:
		*operand = make_immediate(next_random() % 32);
		break;

	case SO_UOFF0:
	case SO_UOFF1:
	case SO_UOFF2:
	case SO_UOFF3:
	case SO_UOFF4:
		scale = kind - SO_UOFF0;
		*operand = make_memory(random_general(number, 1), A64_MEM_OFFSET, (int64_t)(next_random() % 4096) << scale);
		break;

	case SO_SOFF9:
		*operand = make_memory(random_general(number, 1), A64_MEM_OFFSET, (int64_t)(next_random() % 512) - 256);
		break;

	case SO_PRE9:
		*operand = make_memory(random_general(number, 1), A64_MEM_PRE_INDEX, (int64_t)(next_random() % 512) - 256);
		break;

	case SO_POST9:
		*operand = make_memory(random_general(number, 1), A64_MEM_POST_INDEX, (int64_t)(next_random() % 512) - 256);
		break;

	case SO_PAIR2:
	case SO_PAIR3:
	case SO_PAIR4:
		scale = kind - SO_PAIR2 + 2;
		*operand = make_memory(random_general(number, 1), A64_MEM_OFFSET, ((int64_t)(next_random() % 128) - 64) * ((int64_t)1 << scale));
		break;

	case SO_PREPAIR2:
	case SO_PREPAIR3:
	case SO_PREPAIR4:
		scale = kind - SO_PREPAIR2 + 2;
		*operand = make_memory(random_general(number, 1), A64_MEM_PRE_INDEX, ((int64_t)(next_random() % 128) - 64) * ((int64_t)1 << scale));
		break;

	case SO_POSTPAIR2:
	case SO_POSTPAIR3:
	case SO_POSTPAIR4:
		scale = kind - SO_POSTPAIR2 + 2;
		*operand = make_memory(random_general(number, 1), A64_MEM_POST_INDEX, ((int64_t)(next_random() % 128) - 64) * ((int64_t)1 << scale));
		break;

	case SO_REG0:
	case SO_REG1:
	case SO_REG2:
	case SO_REG3:
	case SO_REG4:
		/* A register offset, scaled or not; a byte access marks an explicit "lsl #0" in the value field. */
		scale = kind - SO_REG0;
		*operand = make_memory(random_general(number, 1), A64_MEM_REGISTER, 0);
		operand->index = random_general(next_random() % 32, 0);
		if ((next_random() & 1) != 0) {
			operand->shift_amount = scale;
			if (scale == 0)
				operand->value = 1;
		}
		break;

	case SO_BASE:
		*operand = make_memory(random_general(number, 1), A64_MEM_OFFSET, 0);
		break;

	case SO_COND:
		operand->kind = A64_OPD_COND;
		operand->value = next_random() % 14;
		break;

	case SO_TGT26:
		*operand = make_target(((int64_t)(next_random() % 0x4000000UL) - 0x2000000) * 4);
		break;

	case SO_TGT19:
		*operand = make_target(((int64_t)(next_random() % 0x80000UL) - 0x40000) * 4);
		break;

	case SO_TGTADR:
		*operand = make_target((int64_t)(next_random() % 0x200000UL) - 0x100000);
		break;

	case SO_TGTPAGE:
		*operand = make_target(((int64_t)(next_random() % 0x200000UL) - 0x100000) * 4096);
		break;

	case SO_IMM16SVC:
		*operand = make_immediate(next_random() % 65536);
		break;

	case SO_SYSREG:
		operand->kind = A64_OPD_SYSREG;
		operand->value = ((2U + next_random() % 2U) << 14) | (next_random() % 16384U);
		break;

	case SO_BARRIERNAME:
		operand->kind = A64_OPD_BARRIER;
		operand->value = 1 + next_random() % 15;
		if (operand->value == 4)
			operand->value = 15;
		break;

	case SO_HINT:
		*operand = make_immediate(next_random() % 128);
		break;

	case SO_SYSOPDC:
		operand->kind = A64_OPD_SYSOP;
		operand->value = sysop_table[next_random() % 4].value;
		break;

	case SO_SYSOPIC:
		operand->kind = A64_OPD_SYSOP;
		operand->value = sysop_table[4].value;
		break;

	case SO_BARRIER:
		operand->kind = A64_OPD_BARRIER;
		operand->value = next_random() % 16;
		break;

	default:
		/* The end marker is never passed here. */
		inst->operand_count--;
		break;
	}
}

/*
 * Tells whether two operands are the same: the fields the kind of operand uses.
 */
static int
operands_equal(
	const struct a64_asm_operand *left,
	const struct a64_asm_operand *right)
{
	/* The kind decides which fields count. */
	if (left->kind != right->kind)
		return 0;
	switch (left->kind) {
	case A64_OPD_REG:
		return left->reg == right->reg && left->size == right->size && left->is_fp == right->is_fp;

	case A64_OPD_IMM:
	case A64_OPD_TARGET:
		return left->expr.value == right->expr.value;

	case A64_OPD_MEM:
		if (left->reg != right->reg || left->mem_mode != right->mem_mode)
			return 0;
		if (left->mem_mode == A64_MEM_REGISTER)
			return left->index == right->index && left->shift_amount == right->shift_amount && (left->shift_amount != 0 || left->value == right->value);
		return left->expr.value == right->expr.value;

	case A64_OPD_SHIFT:
		return left->shift_type == right->shift_type && left->shift_amount == right->shift_amount;

	case A64_OPD_COND:
	case A64_OPD_SYSREG:
	case A64_OPD_BARRIER:
	case A64_OPD_SYSOP:
		return left->value == right->value;

	default:
		return 0;
	}
}

/*
 * Tells whether a refusal is one of the overlaps of registers that the generator cannot avoid: the encoder says so in its message.
 */
static int
is_overlap_message(
	const char *message)
{
	/* The three messages of the overlap checks. */
	if (strstr(message, "overlaps") != NULL)
		return 1;
	if (strstr(message, "must differ") != NULL)
		return 1;
	if (strstr(message, "also the transferred") != NULL)
		return 1;
	return 0;
}

/*
 * Writes an operand as text, in the syntax of the assembler.
 */
static void
format_operand(
	const struct a64_asm_operand *operand,
	char *out)
{
	static const char *const conditions[16] = { "eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al", "nv" };
	static const char *const shifts[3] = { "lsl", "lsr", "asr" };
	static const char *const extends[8] = { "uxtb", "uxth", "uxtw", "uxtx", "sxtb", "sxth", "sxtw", "sxtx" };
	char base[16];
	char index[16];
	unsigned number;

	/* Chooses by kind. */
	switch (operand->kind) {
	case A64_OPD_REG:
		if (operand->reg == A64_SP)
			strcpy(out, operand->size == 4 ? "wsp" : "sp");
		else if (operand->reg == A64_XZR)
			strcpy(out, operand->size == 4 ? "wzr" : "xzr");
		else if (operand->is_fp)
			sprintf(out, "%c%u", operand->size == 4 ? 's' : (operand->size == 8 ? 'd' : 'q'), (unsigned)(operand->reg - A64_V0));
		else
			sprintf(out, "%c%u", operand->size == 4 ? 'w' : 'x', (unsigned)(operand->reg - A64_X0));
		break;

	case A64_OPD_IMM:
		sprintf(out, "#%ld", (long)operand->expr.value);
		break;

	case A64_OPD_TARGET:
		sprintf(out, ".%+ld", (long)operand->expr.value);
		break;

	case A64_OPD_MEM:
		number = (unsigned)(operand->reg - A64_X0);
		if (operand->reg == A64_SP)
			strcpy(base, "sp");
		else
			sprintf(base, "x%u", number);
		if (operand->mem_mode == A64_MEM_REGISTER) {
			if (operand->extend == 2 || operand->extend == 6) {
				if (operand->index == A64_XZR)
					strcpy(index, "wzr");
				else
					sprintf(index, "w%u", (unsigned)(operand->index - A64_X0));
			} else if (operand->index == A64_XZR) {
				strcpy(index, "xzr");
			} else {
				sprintf(index, "x%u", (unsigned)(operand->index - A64_X0));
			}

			if (operand->extend != 0) {
				if (operand->shift_amount != 0 || operand->value != 0)
					sprintf(out, "[%s, %s, %s #%u]", base, index, extends[operand->extend & 7], operand->shift_amount);
				else
					sprintf(out, "[%s, %s, %s]", base, index, extends[operand->extend & 7]);
			} else if (operand->shift_amount != 0 || operand->value != 0) {
				sprintf(out, "[%s, %s, lsl #%u]", base, index, operand->shift_amount);
			} else {
				sprintf(out, "[%s, %s]", base, index);
			}
		} else if (operand->mem_mode == A64_MEM_PRE_INDEX) {
			sprintf(out, "[%s, #%ld]!", base, (long)operand->expr.value);
		} else if (operand->mem_mode == A64_MEM_POST_INDEX) {
			sprintf(out, "[%s], #%ld", base, (long)operand->expr.value);
		} else if (operand->expr.value != 0) {
			sprintf(out, "[%s, #%ld]", base, (long)operand->expr.value);
		} else {
			sprintf(out, "[%s]", base);
		}
		break;

	case A64_OPD_SHIFT:
		sprintf(out, "%s #%u", shifts[operand->shift_type % 3], operand->shift_amount);
		break;

	case A64_OPD_EXTEND:
		if (operand->shift_amount != 0)
			sprintf(out, "%s #%u", extends[operand->value & 7], operand->shift_amount);
		else
			strcpy(out, extends[operand->value & 7]);
		break;

	case A64_OPD_COND:
		strcpy(out, conditions[operand->value & 15]);
		break;

	case A64_OPD_SYSREG:
		sprintf(out, "s%u_%u_c%u_c%u_%u", (operand->value >> 14) & 3U, (operand->value >> 11) & 7U, (operand->value >> 7) & 15U, (operand->value >> 3) & 15U, operand->value & 7U);
		break;

	case A64_OPD_SYSOP:
		strcpy(out, "?");
		for (number = 0;
		     number < sizeof(sysop_table) / sizeof(sysop_table[0]);
		     number++) {
			if (sysop_table[number].value == operand->value)
				strcpy(out, sysop_table[number].name);
		}
		break;

	case A64_OPD_BARRIER:
		sprintf(out, "barrier %u", operand->value);
		break;

	default:
		strcpy(out, "?");
		break;
	}
}

/*
 * Writes a decoded instruction as text: the mnemonic and the operands separated by commas.
 */
static void
format_instruction(
	const struct a64dec_inst *decoded,
	char *out)
{
	char operand[96];
	unsigned index;

	/* The mnemonic, a space and each operand. */
	strcpy(out, decoded->mnemonic);
	for (index = 0;
	     index < decoded->operand_count;
	     index++) {
		strcat(out, index == 0 ? " " : ", ");
		format_operand(&decoded->op[index], operand);
		strcat(out, operand);
	}
}

/*
 * Checks that an instruction encoded from random operands decodes to the same instruction, and re-encodes to the same word.
 *
 * The decoder is written from the architecture reference apart from the encoder's table; it spells an instruction by the preferred alias, so a different mnemonic or operand
 * list is compared by the word alone.
 */
static void
test_a64_enc_roundtrip_random(void)
{
	struct a64_asm_inst inst;
	struct a64_asm_inst again;
	struct a64_encoded first;
	struct a64_encoded second;
	struct a64dec_inst decoded;
	const char *message;
	char before[TEXT_SIZE];
	char after[TEXT_SIZE];
	unsigned long total;
	unsigned long refused;
	unsigned long compared;
	unsigned shape_index;
	unsigned operand_index;
	unsigned round;
	unsigned rounds;
	int same;
	int status;

	/* The same sequence on every run. */
	random_state = 20261212U;
	total = 0;
	refused = 0;
	compared = 0;
	rounds = 200000U / (sizeof(shapes) / sizeof(shapes[0])) + 1;

	/* Every shape, many times with random operands. */
	for (shape_index = 0;
	     shape_index < sizeof(shapes) / sizeof(shapes[0]);
	     shape_index++) {
		for (round = 0;
		     round < rounds;
		     round++) {
			/* Builds the instruction of the shape. */
			memset(&inst, 0, sizeof(inst));
			inst.mnemonic = shapes[shape_index].mnemonic;
			for (operand_index = 0;
			     shapes[shape_index].operands[operand_index] != SO_END;
			     operand_index++)
				make_shape_operand(shapes[shape_index].operands[operand_index], &inst);
			total++;

			/* Encodes it; an overlap of registers the architecture leaves unpredictable is refused, anything else is a failure. */
			message = NULL;
			status = a64_encode(&inst, &first, &message);
			if (status != 0) {
				refused++;
				check_count++;
				if (message == NULL || !is_overlap_message(message)) {
					sprintf(check_message, "[%s] generated by shape %u was refused: %s", inst.mnemonic, shape_index, message == NULL ? "(no message)" : message);
					check_fail(__FILE__, __LINE__, check_message);
				}
				continue;
			}

			/* Decodes the word. */
			status = a64dec_decode(first.word, 0, &decoded);
			check_count++;
			if (status != 0) {
				sprintf(check_message, "[%s] encoded to 0x%08lX, which the decoder does not know", inst.mnemonic, (unsigned long)first.word);
				check_fail(__FILE__, __LINE__, check_message);
				continue;
			}

			/* Encodes what was decoded: the same word again. */
			memset(&again, 0, sizeof(again));
			again.mnemonic = decoded.mnemonic;
			again.operand_count = decoded.operand_count;
			for (operand_index = 0;
			     operand_index < decoded.operand_count;
			     operand_index++)
				again.op[operand_index] = decoded.op[operand_index];
			status = a64_encode(&again, &second, &message);
			check_count++;
			if (status != 0 || second.word != first.word) {
				format_instruction(&decoded, after);
				sprintf(check_message, "[%.100s] encoded to 0x%08lX, decoded as [%.200s], which encodes to 0x%08lX (%.200s)", inst.mnemonic, (unsigned long)first.word, after, (unsigned long)second.word, status != 0 ? message : "ok");
				check_fail(__FILE__, __LINE__, check_message);
				continue;
			}

			/* The decoded instruction is the original, when the decoder spells it as the generator did. */
			if (strcmp(decoded.mnemonic, inst.mnemonic) == 0 && decoded.operand_count == inst.operand_count) {
				compared++;
				same = 1;
				for (operand_index = 0;
				     operand_index < inst.operand_count;
				     operand_index++) {
					if (!operands_equal(&inst.op[operand_index], &decoded.op[operand_index]))
						same = 0;
				}
				check_count++;
				if (!same) {
					struct a64dec_inst original;

					memset(&original, 0, sizeof(original));
					strcpy(original.mnemonic, inst.mnemonic);
					original.operand_count = inst.operand_count;
					for (operand_index = 0;
					     operand_index < inst.operand_count;
					     operand_index++)
						original.op[operand_index] = inst.op[operand_index];
					format_instruction(&original, before);
					format_instruction(&decoded, after);
					sprintf(check_message, "[%.200s] encoded to 0x%08lX and decoded as [%.200s]", before, (unsigned long)first.word, after);
					check_fail(__FILE__, __LINE__, check_message);
				}
			}
		}
	}

	/* The generator made the number of instructions it was to, and almost all were compared operand by operand. */
	CHECK(total >= 200000UL);
	CHECK(refused * 20 < total);
	CHECK(compared * 10 > total * 7);
}

/*
 * One instruction word worked out by hand and the text of the instruction the decoder must return for it.
 */
struct known_word {
	uint32_t word;
	const char *text;
};

/*
 * The words of the decoder's test, each built from the diagram of its instruction (the formulas are those of the tables above).
 */
static const struct known_word known_words[] = {
	{ 0xAA1F03FDU, "mov x29, xzr" },
	{ 0x910003F3U, "mov x19, sp" },
	{ 0xF9400274U, "ldr x20, [x19]" },
	{ 0x91002275U, "add x21, x19, #8" },
	{ 0x8B140EB6U, "add x22, x21, x20, lsl #3" },
	{ 0x94000000U, "bl .+0" },
	{ 0x17FFFFFFU, "b .-4" },
	{ 0xD503205FU, "wfe" },
	{ 0xD503201FU, "nop" },
	{ 0xD4000001U, "svc #0" },
	{ 0xD42000A0U, "brk #5" },
	{ 0xA9BE53F3U, "stp x19, x20, [sp, #-32]!" },
	{ 0xF9000BF5U, "str x21, [sp, #16]" },
	{ 0xA8C253F3U, "ldp x19, x20, [sp], #32" },
	{ 0xA9018820U, "stp x0, x2, [x1, #24]" },
	{ 0x927CEEA9U, "and x9, x21, #-16" },
	{ 0xB200F3E1U, "orr x1, xzr, #6148914691236517205" },
	{ 0xD2801528U, "movz x8, #169" },
	{ 0x52800000U, "movz w0, #0" },
	{ 0xF2C24685U, "movk x5, #4660, lsl #32" },
	{ 0x92800001U, "movn x1, #0" },
	{ 0xD63F0260U, "blr x19" },
	{ 0xD61F0000U, "br x0" },
	{ 0x9100013FU, "mov sp, x9" },
	{ 0xD65F03C0U, "ret" },
	{ 0xD65F0020U, "ret x1" },
	{ 0xD37DF020U, "lsl x0, x1, #3" },
	{ 0xD345FC20U, "lsr x0, x1, #5" },
	{ 0x9345FC20U, "asr x0, x1, #5" },
	{ 0x93407C20U, "sxtw x0, w1" },
	{ 0x53001C20U, "uxtb w0, w1" },
	{ 0x1A9F17E0U, "cset w0, eq" },
	{ 0x9A9F07E0U, "cset x0, ne" },
	{ 0xEB02003FU, "cmp x1, x2" },
	{ 0xB100103FU, "cmn x1, #4" },
	{ 0xCB0203E1U, "neg x1, x2" },
	{ 0xAA2203E1U, "mvn x1, x2" },
	{ 0x9B027C20U, "mul x0, x1, x2" },
	{ 0xF85F8020U, "ldur x0, [x1, #-8]" },
	{ 0xB8A379E3U, "ldrsw x3, [x15, x3, lsl #2]" },
	{ 0xF8626820U, "ldr x0, [x1, x2]" },
	{ 0x3DC003E1U, "ldr q1, [sp]" },
	{ 0xBD001022U, "str s2, [x1, #16]" },
	{ 0x1E622820U, "fadd d0, d1, d2" },
	{ 0x9E6703E0U, "fmov d0, xzr" },
	{ 0x1E222020U, "fcmp s1, s2" },
	{ 0x1E22C041U, "fcvt d1, s2" },
	{ 0xD53BD040U, "mrs x0, s3_3_c13_c0_2" },
	{ 0x1AC02C20U, "ror w0, w1, w0" },
	{ 0x93C16420U, "ror x0, x1, #25" },
	{ 0x93C32041U, "extr x1, x2, x3, #8" },
	{ 0xD51BD040U, "msr s3_3_c13_c0_2, x0" },
	{ 0xD503207FU, "wfi" },
	{ 0xD503203FU, "yield" },
	{ 0xD503233FU, "hint #25" },
	{ 0xD5033F9FU, "dsb barrier 15" },
	{ 0xD5033FDFU, "isb" },
	{ 0xD50B7B21U, "dc cvau, x1" },
	{ 0xD50B7525U, "ic ivau, x5" },
	{ 0xD5033BBFU, "dmb barrier 11" },
	{ 0xD5033F5FU, "clrex" },
	{ 0xC85FFD2CU, "ldaxr x12, [x9]" },
	{ 0xC80FFD2DU, "stlxr w15, x13, [x9]" },
	{ 0x889FFFE2U, "stlr w2, [sp]" },
	{ 0x54000021U, "b.ne .+4" },
	{ 0x54FFFFEDU, "b.le .-4" },
	{ 0xB5000020U, "cbnz x0, .+4" },
	{ 0x34000047U, "cbz w7, .+8" },
	{ 0x10000040U, "adr x0, .+8" },
	{ 0xB0000000U, "adrp x0, .+4096" },
	{ 0x1100003FU, "mov wsp, w1" },
	{ 0xCB2F63FFU, "sub sp, sp, x15" },
	{ 0x36000000U, "tbz w0, #0, .+0" },
	{ 0xB7400043U, "tbnz x3, #40, .+8" },
	{ 0xB822D820U, "str w0, [x1, w2, sxtw #2]" },
	{ 0xF8625820U, "ldr x0, [x1, w2, uxtw #3]" },
	{ 0x8B020C20U, "add x0, x1, x2, lsl #3" },
	{ 0x8B22C820U, "add x0, x1, w2, sxtw #2" },
	{ 0xCB224020U, "sub x0, x1, w2, uxtw" },
	{ 0x91400441U, "add x1, x2, #1, lsl #12" },
};

/*
 * Words the encoder never writes, which the decoder must refuse: reserved space, instructions outside the subset, and instructions with a field the aliases do not cover.
 */
static const uint32_t unknown_words[] = {
	0x00000000U,	/* reserved */
	0xFFFFFFFFU,	/* unallocated */
	0xD500409FU,	/* MSR SPSEL, #0: the PSTATE form */
	0xD5087640U,	/* DC ISW, x0: an operation of EL1 */
	0xD508751FU,	/* IC IALLU */
	0x71000400U,	/* SUBS w0, w0, #1: the flags are set and the destination is not the zero register */
	0x31000400U,	/* ADDS w0, w0, #1 */
	0x72000400U,	/* ANDS w0, w0, #bitmask */
	0x8A200020U,	/* BIC x0, x1, x0 */
	0xCA200020U,	/* EON x0, x1, x0 */
	0x9BA10C20U,	/* UMADDL x0, w1, w1, x3 */
	0x9B028C20U,	/* MSUB x0, x1, x2, x3 */
	0x5AC00020U,	/* RBIT w0, w1 */
	0xDAC00820U,	/* REV32 x0, x1 */
	0x1A800020U,	/* CSEL w0, w1, w0, eq */
	0x1A9F07E0U | (14U << 12),	/* CSINC w0, wzr, wzr, al-inverted: no CSET alias */
	0x13000820U | (1U << 22),	/* a 32-bit bitfield move with N set: reserved */
	0x33000820U,	/* BFM w0, w1, #0, #2 */
	0xD3400420U | (1U << 10),	/* UBFM x0, x1, #0, #2 with a field no alias covers */
	0x39C00000U,	/* LDRSB w0, [x0] */
	0x79800000U,	/* LDRSH x0, [x0] */
	0xF9800000U,	/* PRFM */
	0x38400000U | (2U << 10),	/* LDTR family (unprivileged) */
	0x28000000U,	/* STNP w0, w0, [x0] */
	0xA9400000U | (31U << 10) | (1U << 30) | (1U << 31),	/* a pair with an unallocated opc */
	0xC8607C00U,	/* CAS family or LDXP, not the acquire forms */
	0x08400000U,	/* LDXRB w0, [x0] */
	0x0E208400U,	/* ADD V0.8B, V0.8B, V0.8B (Advanced SIMD) */
	0x1E201000U,	/* FMOV s0, #imm */
	0x1E204020U | (1U << 15),	/* FABS or another one-source operation */
	0x1E202000U | (1U << 14),	/* a compare with the zero operand form's op field set */
	0x1F000000U,	/* FMADD s0, s0, s0, s0 */
	0x1E602C00U | (1U << 12),	/* FMAX d0, d0, d0 */
	0x1E620000U | (3U << 19),	/* SCVTF with a rounding mode */
	0x9E6F0000U,	/* FMOV Vd.D[1], Xn */
	0x1E6E0000U,	/* FJCVTZS and the like */
	0xD4000002U,	/* SVC variant with LL = 10 */
	0xD4400001U,	/* HLT-like exception */
	0xD61F0400U,	/* BR with a non-zero op3 field */
	0xD6BF0000U,	/* an unallocated branch-register opcode */
	0xD5280000U,	/* SYSL: op0 = 1 with L = 1 */
	0x54000010U,	/* B.cond with bit 4 set (BC.cond) */
	0x54FFFFEFU,	/* B.cond with the condition NV */
	0x1B008000U | (31U << 10) | (1U << 15),	/* MSUB w0, w0, w0, wzr */
	0x0B206000U | (2U << 16) | (1U << 5)	/* ADD (extended register) 32-bit with option 011: only the 64-bit form is in the subset */
};

static void check_decoded(uint32_t word, const char *expected);
static int is_first_word(const char *text, const char *name);
static void check_mnemonic_has_vector(const char *name);

/*
 * Decodes a word and compares the text of the result with the expected text.
 */
static void
check_decoded(
	uint32_t word,
	const char *expected)
{
	struct a64dec_inst decoded;
	char text[TEXT_SIZE];
	int status;

	/* The word must be an instruction of the subset. */
	status = a64dec_decode(word, 0, &decoded);
	check_count++;
	if (status != 0) {
		sprintf(check_message, "0x%08lX was not decoded, expected [%s]", (unsigned long)word, expected);
		check_fail(__FILE__, __LINE__, check_message);
		return;
	}

	/* The instruction is the one that was worked out. */
	format_instruction(&decoded, text);
	check_count++;
	if (strcmp(text, expected) != 0) {
		sprintf(check_message, "0x%08lX decoded as [%s], expected [%s]", (unsigned long)word, text, expected);
		check_fail(__FILE__, __LINE__, check_message);
	}
}

/*
 * Checks the decoder on words built by hand, apart from the encoder, and on words it must refuse.
 */
static void
test_a64_dec_known_words(void)
{
	struct a64dec_inst decoded;
	unsigned index;
	int status;

	/* Every word of the table. */
	for (index = 0;
	     index < sizeof(known_words) / sizeof(known_words[0]);
	     index++)
		check_decoded(known_words[index].word, known_words[index].text);

	/* The words outside the subset. */
	for (index = 0;
	     index < sizeof(unknown_words) / sizeof(unknown_words[0]);
	     index++) {
		status = a64dec_decode(unknown_words[index], 0, &decoded);
		check_count++;
		if (status == 0) {
			format_instruction(&decoded, check_message);
			sprintf(check_message + strlen(check_message), " was decoded from 0x%08lX, which is outside the subset", (unsigned long)unknown_words[index]);
			check_fail(__FILE__, __LINE__, check_message);
		}
	}
}

/*
 * Tells whether a text starts with the mnemonic: the first word of the text is the name.
 */
static int
is_first_word(
	const char *text,
	const char *name)
{
	size_t length;

	/* The name, then a space or the end of the text. */
	length = strlen(name);
	if (strncmp(text, name, length) != 0)
		return 0;
	if (text[length] != ' ' && text[length] != '\0')
		return 0;

	/* The text starts with the name. */
	return 1;
}

/*
 * Checks that one mnemonic is the first word of at least one vector, of any of the tables.
 */
static void
check_mnemonic_has_vector(
	const char *name)
{
	const struct a64_vector *tables[19];
	unsigned counts[19];
	unsigned table;
	unsigned index;
	int found;

	/* The tables of vectors that hold one instruction each. */
	tables[0] = crt_vectors;
	counts[0] = sizeof(crt_vectors) / sizeof(crt_vectors[0]);
	tables[1] = addsub_vectors;
	counts[1] = sizeof(addsub_vectors) / sizeof(addsub_vectors[0]);
	tables[2] = logimm_vectors;
	counts[2] = sizeof(logimm_vectors) / sizeof(logimm_vectors[0]);
	tables[3] = logreg_vectors;
	counts[3] = sizeof(logreg_vectors) / sizeof(logreg_vectors[0]);
	tables[4] = movimm_vectors;
	counts[4] = sizeof(movimm_vectors) / sizeof(movimm_vectors[0]);
	tables[5] = shift_vectors;
	counts[5] = sizeof(shift_vectors) / sizeof(shift_vectors[0]);
	tables[6] = ldst_vectors;
	counts[6] = sizeof(ldst_vectors) / sizeof(ldst_vectors[0]);
	tables[7] = branch_vectors;
	counts[7] = sizeof(branch_vectors) / sizeof(branch_vectors[0]);
	tables[8] = fp_vectors;
	counts[8] = sizeof(fp_vectors) / sizeof(fp_vectors[0]);
	tables[9] = system_vectors;
	counts[9] = sizeof(system_vectors) / sizeof(system_vectors[0]);
	tables[10] = atomic_vectors;
	counts[10] = sizeof(atomic_vectors) / sizeof(atomic_vectors[0]);
	tables[11] = dp_vectors;
	counts[11] = sizeof(dp_vectors) / sizeof(dp_vectors[0]);
	tables[12] = vec_int_vectors;
	counts[12] = sizeof(vec_int_vectors) / sizeof(vec_int_vectors[0]);
	tables[13] = vec_long_vectors;
	counts[13] = sizeof(vec_long_vectors) / sizeof(vec_long_vectors[0]);
	tables[14] = vec_elem_vectors;
	counts[14] = sizeof(vec_elem_vectors) / sizeof(vec_elem_vectors[0]);
	tables[15] = vec_lane_vectors;
	counts[15] = sizeof(vec_lane_vectors) / sizeof(vec_lane_vectors[0]);
	tables[16] = vec_imm_vectors;
	counts[16] = sizeof(vec_imm_vectors) / sizeof(vec_imm_vectors[0]);
	tables[17] = vec_mem_vectors;
	counts[17] = sizeof(vec_mem_vectors) / sizeof(vec_mem_vectors[0]);
	tables[18] = vec_fp_vectors;
	counts[18] = sizeof(vec_fp_vectors) / sizeof(vec_fp_vectors[0]);

	/* Looks for a row that starts with the name. */
	found = 0;
	for (table = 0;
	     table < 19 && !found;
	     table++) {
		for (index = 0;
		     index < counts[table];
		     index++) {
			if (is_first_word(tables[table][index].text, name)) {
				found = 1;
				break;
			}
		}
	}

	/* The instructions that leave a relocation have their own table. */
	for (index = 0;
	     index < sizeof(reloc_vectors) / sizeof(reloc_vectors[0]);
	     index++) {
		if (is_first_word(reloc_vectors[index].text, name))
			found = 1;
	}

	/* A mnemonic of the encoder with no worked example is a gap of the tests. */
	check_count++;
	if (!found) {
		sprintf(check_message, "mnemonic '%s' has no vector", name);
		check_fail(__FILE__, __LINE__, check_message);
	}
}

/*
 * Checks that every mnemonic the encoder writes has a vector worked out by hand.
 */
static void
test_a64_enc_every_mnemonic_has_vector(void)
{
	static const char *const mnemonics[] = {
		"mov", "movz", "movk", "movn", "adr", "adrp", "add", "sub", "cmp", "cmn", "neg", "and", "orr", "eor", "mvn", "tst", "mul", "sdiv", "udiv", "lsl", "lsr",
		"adds", "subs", "negs", "ands", "bic", "bics", "orn", "eon", "adc", "adcs", "sbc", "sbcs", "ngc", "ngcs",
		"asr", "sxtb", "sxth", "sxtw", "uxtb", "uxth", "rev", "rev16", "cset", "ldr", "str", "ldrb", "ldrh", "strb", "strh", "ldrsw", "ldur", "stur", "ldurb",
		"ldurh", "sturb", "sturh", "ldursw", "ldp", "stp", "b", "bl", "br", "blr", "ret", "cbz", "cbnz", "tbz", "tbnz", "svc", "brk", "wfe", "nop", "mrs", "fmov", "fadd",
		"fsub", "fmul", "fdiv", "fneg", "fcmp", "scvtf", "ucvtf", "fcvtzs", "fcvtzu", "fcvt", "ldar", "ldarb", "ldarh", "stlr", "stlrb", "stlrh", "ldaxr",
		"ldaxrb", "ldaxrh", "stlxr", "stlxrb", "stlxrh", "clrex", "dmb", "b.eq", "b.ne", "b.hs", "b.lo", "b.mi", "b.pl", "b.vs", "b.vc", "b.hi", "b.ls",
		"b.ge", "b.lt", "b.gt", "b.le", "b.al", "b.cs", "b.cc",
		"msr", "isb", "dsb", "yield", "wfi", "sev", "sevl", "hint", "dc", "ic", "tlbi", "eret",
		"csel", "csinc", "csinv", "csneg", "csetm", "cinc", "cinv", "cneg", "ccmn", "ccmp", "madd", "msub", "mneg", "smaddl", "smsubl", "umaddl",
		"umsubl", "smull", "smnegl", "umull", "umnegl", "smulh", "umulh", "rbit", "rev32", "rev64", "clz", "cls", "lslv", "lsrv", "asrv", "rorv",
		"crc32b", "crc32h", "crc32w", "crc32x", "crc32cb", "crc32ch", "crc32cw", "crc32cx", "sbfm", "bfm", "ubfm", "sbfx", "bfxil", "ubfx", "sbfiz",
		"bfi", "ubfiz", "bfc", "extr", "ror", "ldrsb", "ldrsh", "ldursb", "ldursh", "prfm", "prfum", "ldnp", "stnp", "ldpsw", "ldxr", "ldxrb", "ldxrh",
		"stxr", "stxrb", "stxrh", "ldxp", "ldaxp", "stxp", "stlxp", "fmadd", "fmsub", "fnmadd", "fnmsub", "fabs", "fsqrt", "frintn", "frintp",
		"frintm", "frintz", "frinta", "frintx", "frinti", "fmax", "fmin", "fmaxnm", "fminnm", "fnmul", "fcsel", "fccmp", "fccmpe", "fcmpe",
		"fcvtns", "fcvtnu", "fcvtps", "fcvtpu", "fcvtms", "fcvtmu", "fcvtas", "fcvtau", "ldtr", "sttr", "ldtrb", "sttrb", "ldtrh", "sttrh",
		"ldtrsb", "ldtrsh", "ldtrsw", "at", "hlt", "dcps1", "dcps2", "dcps3", "drps", "udf", "ssbb", "pssbb",
		"shadd", "uhadd", "sqadd", "uqadd", "srhadd", "urhadd", "shsub", "uhsub", "sqsub", "uqsub", "cmgt", "cmhi", "cmge", "cmhs", "cmtst",
		"cmeq", "cmlt", "cmlo", "cmle", "cmls", "sshl", "ushl", "sqshl", "uqshl", "srshl", "urshl", "sqrshl", "uqrshl", "smax", "umax", "smin",
		"umin", "sabd", "uabd", "saba", "uaba", "mla", "mls", "pmul", "smaxp", "umaxp", "sminp", "uminp", "sqdmulh", "sqrdmulh", "addp", "bsl",
		"bit", "bif", "saddlp", "uaddlp", "suqadd", "usqadd", "cnt", "not", "sadalp", "uadalp", "sqabs", "sqneg", "abs", "xtn", "xtn2", "sqxtun",
		"sqxtun2", "sqxtn", "sqxtn2", "uqxtn", "uqxtn2", "shll", "shll2", "saddlv", "uaddlv", "smaxv", "umaxv", "sminv", "uminv", "addv",
		"saddl", "saddl2", "uaddl", "uaddl2", "saddw", "saddw2", "uaddw", "uaddw2", "ssubl", "ssubl2", "usubl", "usubl2", "ssubw", "ssubw2",
		"usubw", "usubw2", "addhn", "addhn2", "raddhn", "raddhn2", "sabal", "sabal2", "uabal", "uabal2", "subhn", "subhn2", "rsubhn", "rsubhn2",
		"sabdl", "sabdl2", "uabdl", "uabdl2", "smlal", "smlal2", "umlal", "umlal2", "sqdmlal", "sqdmlal2", "smlsl", "smlsl2", "umlsl", "umlsl2",
		"sqdmlsl", "sqdmlsl2", "smull2", "umull2", "sqdmull", "sqdmull2", "pmull", "pmull2",
		"fmla", "fmls", "fmulx", "sshr", "ushr", "ssra", "usra", "srshr", "urshr", "srsra", "ursra", "sri", "shl", "sli", "sqshlu", "shrn",
		"shrn2", "rshrn", "rshrn2", "sqshrun", "sqshrun2", "sqrshrun", "sqrshrun2", "sqshrn", "sqshrn2", "uqshrn", "uqshrn2", "sqrshrn",
		"sqrshrn2", "uqrshrn", "uqrshrn2", "sshll", "sshll2", "ushll", "ushll2", "sxtl", "sxtl2", "uxtl", "uxtl2",
		"dup", "smov", "umov", "ins", "uzp1", "trn1", "zip1", "uzp2", "trn2", "zip2", "ext", "tbl", "tbx",
		"movi", "mvni",
		"ld1", "ld2", "ld3", "ld4", "st1", "st2", "st3", "st4", "ld1r", "ld2r", "ld3r", "ld4r",
		"fcmeq", "frecps", "frsqrts", "fmaxnmp", "faddp", "fcmge", "facge", "fmaxp", "fminnmp", "fabd", "fcmgt", "facgt", "fminp", "fcmle",
		"fcmlt", "facle", "faclt", "fcvtn", "fcvtn2", "fcvtl", "fcvtl2", "fcvtxn", "fcvtxn2", "urecpe", "ursqrte", "frecpe", "frsqrte", "frecpx",
		"fmaxnmv", "fmaxv", "fminnmv", "fminv"
	};
	unsigned index;

	/* Every mnemonic of the list. */
	for (index = 0;
	     index < sizeof(mnemonics) / sizeof(mnemonics[0]);
	     index++)
		check_mnemonic_has_vector(mnemonics[index]);
}

/*
 * Checks the conditional selects and compares, the multiplies, the one- and two-source operations, CRC32, the bitfield moves and extract.
 */
static void
test_a64_enc_data_processing(void)
{
	/* Every row of the table. */
	run_vectors(dp_vectors, sizeof(dp_vectors) / sizeof(dp_vectors[0]));
}

/*
 * Checks the ends of the ranges of tbz and of the literal loads with labels, and .xword of negative numbers and differences.
 *
 * Every word is worked out by hand: tbz x0, #0 is 0x36000000 with the word
 * offset at bits 18:5 (-32768 is 0x2000, 32764 is 0x1FFF); ldrsw x0 is
 * 0x98000000 and prfm pldl1keep 0xD8000000 with it at bits 23:5 (1048572 is
 * 0x3FFFF, -1048576 is 0x40000).
 */
static void
test_a64_enc_range_edges(void)
{
	static const struct {
		const char *text;
		unsigned index;
		uint32_t word;
	} edges[] = {
		{ "a:\n\t.skip 32768\n\ttbz x0, #0, a\n", 8192, 0x36040000U },
		{ "\ttbz x0, #0, a\n\t.skip 32760\na:\n", 0, 0x3603FFE0U },
		{ "\tldrsw x0, a\n\t.skip 1048568\na:\n", 0, 0x987FFFE0U },
		{ "a:\n\t.skip 1048576\n\tldrsw x0, a\n", 262144, 0x98800000U },
		{ "\tprfm pldl1keep, a\n\t.skip 1048568\na:\n", 0, 0xD87FFFE0U },
		{ "a:\n\t.skip 1048576\n\tprfm pldl1keep, a\n", 262144, 0xD8800000U }
	};
	static const char *const out_of_range[] = {
		"a:\n\t.skip 32772\n\ttbz x0, #0, a\n",
		"\ttbz x0, #0, a\n\t.skip 32764\na:\n",
		"\tldrsw x0, a\n\t.skip 1048572\na:\n",
		"a:\n\t.skip 1048580\n\tldrsw x0, a\n",
		"\tprfm pldl1keep, a\n\t.skip 1048572\na:\n",
		"a:\n\t.skip 1048580\n\tprfm pldl1keep, a\n",
		"\tldrsw x0, a\n\t.skip 2\na:\n",
		"\tprfm pldl1keep, a\n\t.skip 2\na:\n"
	};
	static const uint32_t data_words[] = { 0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFEU, 0xFFFFFFFFU, 0x00000020U, 0, 0xFFFFFFE0U, 0xFFFFFFFFU };
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	unsigned index;
	int status;

	/* The furthest a label may be, in each direction. */
	for (index = 0;
	     index < sizeof(edges) / sizeof(edges[0]);
	     index++) {
		status = assemble_text(edges[index].text, &obj, &diag);
		section = text_section(&obj);
		check_count++;
		if (status != 0 || diag.error_count != 0 || word_at(section, edges[index].index) != edges[index].word) {
			sprintf(check_message, "[%.100s] does not give the word 0x%08lX", edges[index].text, (unsigned long)edges[index].word);
			check_fail(__FILE__, __LINE__, check_message);
		}
		zc_obj_free(&obj);
	}

	/* One step further, and a label that is not whole words away. */
	for (index = 0;
	     index < sizeof(out_of_range) / sizeof(out_of_range[0]);
	     index++) {
		status = assemble_text(out_of_range[index], &obj, &diag);
		check_count++;
		if (status == 0 && diag.error_count == 0) {
			sprintf(check_message, "[%.100s] was accepted", out_of_range[index]);
			check_fail(__FILE__, __LINE__, check_message);
		}
		zc_obj_free(&obj);
	}

	/* A negative number and a difference of labels in words of 8 bytes: -1, -2, b - a = 32 and a - b = -32. */
	check_program("a:\n\t.xword -1\n\t.xword -2\n\t.xword b - a\n\t.xword a - b\nb:\n", data_words, 8, 0);
}

/*
 * Checks the vector instructions of each family.
 */
static void
test_a64_enc_vector(void)
{
	/* The integer instructions. */
	run_vectors(vec_int_vectors, sizeof(vec_int_vectors) / sizeof(vec_int_vectors[0]));

	/* The long, wide and narrowing instructions. */
	run_vectors(vec_long_vectors, sizeof(vec_long_vectors) / sizeof(vec_long_vectors[0]));

	/* The instructions by an indexed element and the shifts by an immediate. */
	run_vectors(vec_elem_vectors, sizeof(vec_elem_vectors) / sizeof(vec_elem_vectors[0]));

	/* The instructions on lanes, the permutations and the table lookups. */
	run_vectors(vec_lane_vectors, sizeof(vec_lane_vectors) / sizeof(vec_lane_vectors[0]));

	/* The instructions with a modified immediate. */
	run_vectors(vec_imm_vectors, sizeof(vec_imm_vectors) / sizeof(vec_imm_vectors[0]));

	/* The loads and stores of structures. */
	run_vectors(vec_mem_vectors, sizeof(vec_mem_vectors) / sizeof(vec_mem_vectors[0]));

	/* The floating-point instructions. */
	run_vectors(vec_fp_vectors, sizeof(vec_fp_vectors) / sizeof(vec_fp_vectors[0]));
}
/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_a64_enc_crt_instructions();
	test_a64_enc_registers();
	test_a64_enc_add_sub_imm();
	test_a64_enc_logical_imm();
	test_a64_enc_mov_aliases();
	test_a64_enc_shifts_extends();
	test_a64_enc_data_processing();
	test_a64_enc_range_edges();
	test_a64_enc_vector();
	test_a64_enc_load_store();
	test_a64_enc_branches();
	test_a64_enc_fp();
	test_a64_enc_system();
	test_a64_enc_fixups();
	test_a64_as_data_fixups();
	test_a64_as_directives();
	test_a64_logical_immediate_vectors();
	test_a64_add_immediate_vectors();
	test_a64_patch_field();
	test_a64_enc_literals_and_differences();
	test_a64_enc_atomics_tls();
	test_a64_enc_tls_local_symbol();
	test_a64_enc_got_local_symbol();
	test_a64_enc_address_groups();
	test_a64_enc_label_names();
	test_a64_enc_upper_case();
	test_a64_enc_errors();
	test_a64_enc_roundtrip_random();
	test_a64_dec_known_words();
	test_a64_enc_every_mnemonic_has_vector();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_enc");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
