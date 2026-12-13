/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the independent PowerPC decoder.
 *
 * The decoder is written from the programming environments manuals alone.
 * The tests are of four kinds.  The worked vectors give a word built by hand
 * from the instruction layouts of the manuals (the primary opcode in bits 0-5,
 * the register fields, the extended opcode and the record bit at the places
 * the manual's figure for the instruction gives them) and the text it must
 * decode to; each row names the manual's page and the field values the word
 * was built from, and the instructions of the 64-bit architecture come first.
 * The simplified-mnemonic tests give, for each extended mnemonic, words just
 * inside and just outside the range that gets the name.  The refusal tests give
 * words with a reserved bit set, an invalid form, an unassigned extended
 * opcode or an instruction outside the decoder, and every truncated output
 * buffer.  The random test decodes a million words and checks the shape of
 * every text and that the 32-bit mode never accepts what the 64-bit mode
 * refuses.
 *
 * Values referenced: [PEM32] Appendix A Table A-2 and chapter 8 (the layout
 * figure of each instruction), [PEM64] Appendix A Table A-2 and chapter 8 (the
 * 64-bit instructions), [PEM32] Appendix F (the simplified mnemonics).
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"
#include "tests/ppcdec.h"

/* The most characters of the text of one instruction, with its terminator. */
#define TEXT_SIZE		128

/* How many random words the random test decodes in each mode. */
#define RANDOM_WORDS		1000000UL

/* How many worked vectors the table has at least (the generator of the table must not lose rows). */
#define VECTOR_MINIMUM		350UL

/* Which modes a worked vector decodes in. */
enum dec_modes {
	DEC_BOTH,		/* the same text in the 32-bit and the 64-bit mode */
	DEC_64ONLY		/* the text in the 64-bit mode, refused in the 32-bit mode */
};

/*
 * One worked vector: a word built by hand, the text it decodes to, and how
 * the manual's layout gives the word.
 */
struct dec_vector {
	uint32_t word;			/* the instruction word */
	int modes;			/* enum dec_modes */
	const char *text;		/* the canonical text (the 64-bit mode's when the modes differ) */
	const char *derivation;		/* the manual's page, and the fields the word was built from */
};

/*
 * One boundary of a simplified mnemonic: the text in each mode.
 */
struct simplified_vector {
	uint32_t word;			/* the instruction word */
	const char *text64;		/* the text in the 64-bit mode */
	const char *text32;		/* the text in the 32-bit mode, or NULL when the mode refuses the word */
	const char *derivation;		/* the manual's page, and the fields the word was built from */
};

/*
 * One word that must be refused in both modes, and why.
 */
struct refused_word {
	uint32_t word;			/* the word */
	const char *reason;		/* the rule of the manual the word breaks */
};

/*
 * The mnemonics of the 64-bit architecture that the worked vectors must cover
 * (the generator of the table and the table must agree on this list).
 */
static const char *const sixty_four_bit_names[] = {
	"ld", "ldu", "lwa", "std", "stdu", "ldx", "ldux", "lwax", "lwaux", "stdx",
	"stdux", "ldarx", "stdcx.", "mulld", "mulhd", "mulhdu", "divd", "divdu",
	"sld", "srd", "srad", "sradi", "extsw", "cntlzd", "rldicl", "rldicr",
	"rldic", "rldimi", "rldcl", "rldcr", "fctid", "fctidz", "fcfid", "td",
	"tdi", "cmpd", "cmpdi", "cmpld", "cmpldi", "lwsync", "sldi", "srdi",
	"clrldi", "clrrdi", NULL
};

/*
 * The worked vectors.
 *
 * Every row's word is built from the fields named in its derivation, the
 * extended opcodes of the layout, and bit 0 as the most significant bit.  The
 * registers in a row are all different where the layout has several, so that a
 * swapped field is seen.
 *
 * Values referenced: [PEM32] Appendix A Table A-2 and chapter 8, [PEM64]
 * Appendix A Table A-2 and chapter 8 (the page of each row is in its
 * derivation).
 */
static const struct dec_vector dec_vectors[] = {
	{ 0x2C230000UL, DEC_64ONLY, "cmpdi\t%r3, 0",
	  "[PEM64] p325 cmpi: opcd 11, crfD 0, L 1, ra 3, imm 0x0" },
	{ 0x2D25FFFBUL, DEC_64ONLY, "cmpdi\t%cr2, %r5, -5",
	  "[PEM64] p325 cmpi: opcd 11, crfD 2, L 1, ra 5, imm 0xFFFB" },
	{ 0x28230001UL, DEC_64ONLY, "cmpldi\t%r3, 1",
	  "[PEM64] p327 cmpli: opcd 10, crfD 0, L 1, ra 3, imm 0x1" },
	{ 0x29A88000UL, DEC_64ONLY, "cmpldi\t%cr3, %r8, 32768",
	  "[PEM64] p327 cmpli: opcd 10, crfD 3, L 1, ra 8, imm 0x8000" },
	{ 0x7C232000UL, DEC_64ONLY, "cmpd\t%r3, %r4",
	  "[PEM64] p324 cmp: opcd 31, crfD 0, L 1, ra 3, rb 4, xo 0" },
	{ 0x7EA63800UL, DEC_64ONLY, "cmpd\t%cr5, %r6, %r7",
	  "[PEM64] p324 cmp: opcd 31, crfD 5, L 1, ra 6, rb 7, xo 0" },
	{ 0x7C232040UL, DEC_64ONLY, "cmpld\t%r3, %r4",
	  "[PEM64] p326 cmpl: opcd 31, crfD 0, L 1, ra 3, rb 4, xo 32" },
	{ 0x7E2A5840UL, DEC_64ONLY, "cmpld\t%cr4, %r10, %r11",
	  "[PEM64] p326 cmpl: opcd 31, crfD 4, L 1, ra 10, rb 11, xo 32" },
	{ 0x0885FFFEUL, DEC_64ONLY, "tdi\t4, %r5, -2",
	  "[PEM64] p535 tdi: opcd 2, rt/rs 4, ra 5, imm 0xFFFE" },
	{ 0x0BE00000UL, DEC_64ONLY, "tdi\t31, %r0, 0",
	  "[PEM64] p535 tdi: opcd 2, rt/rs 31, ra 0, imm 0x0" },
	{ 0x7C832888UL, DEC_64ONLY, "td\t4, %r3, %r5",
	  "[PEM64] p534 td: opcd 31, f1 4, f2 3, f3 5, xo 68, Rc 0" },
	{ 0x7FE00088UL, DEC_64ONLY, "td\t31, %r0, %r0",
	  "[PEM64] p534 td: opcd 31, f1 31, f2 0, f3 0, xo 68, Rc 0" },
	{ 0xE8610008UL, DEC_64ONLY, "ld\t%r3, 8(%r1)",
	  "[PEM64] p397 ld: opcd 58, rt/rs 3, ra 1, ds 8 (0x8), xo 0" },
	{ 0xE8410018UL, DEC_64ONLY, "ld\t%r2, 24(%r1)",
	  "[PEM64] p397 ld: opcd 58, rt/rs 2, ra 1, ds 24 (0x18), xo 0" },
	{ 0xEBE00000UL, DEC_64ONLY, "ld\t%r31, 0(%r0)",
	  "[PEM64] p397 ld: opcd 58, rt/rs 31, ra 0, ds 0 (0x0), xo 0" },
	{ 0xE8A6FFF8UL, DEC_64ONLY, "ld\t%r5, -8(%r6)",
	  "[PEM64] p397 ld: opcd 58, rt/rs 5, ra 6, ds -8 (0xFFF8), xo 0" },
	{ 0xE8A67FFCUL, DEC_64ONLY, "ld\t%r5, 32764(%r6)",
	  "[PEM64] p397 ld: opcd 58, rt/rs 5, ra 6, ds 32764 (0x7FFC), xo 0" },
	{ 0xE8A68000UL, DEC_64ONLY, "ld\t%r5, -32768(%r6)",
	  "[PEM64] p397 ld: opcd 58, rt/rs 5, ra 6, ds -32768 (0x8000), xo 0" },
	{ 0xE8640011UL, DEC_64ONLY, "ldu\t%r3, 16(%r4)",
	  "[PEM64] p399 ldu: opcd 58, rt/rs 3, ra 4, ds 16 (0x10), xo 1" },
	{ 0xE92AFFF1UL, DEC_64ONLY, "ldu\t%r9, -16(%r10)",
	  "[PEM64] p399 ldu: opcd 58, rt/rs 9, ra 10, ds -16 (0xFFF0), xo 1" },
	{ 0xE864000EUL, DEC_64ONLY, "lwa\t%r3, 12(%r4)",
	  "[PEM64] p422 lwa: opcd 58, rt/rs 3, ra 4, ds 12 (0xC), xo 2" },
	{ 0xEBC0FFFEUL, DEC_64ONLY, "lwa\t%r30, -4(%r0)",
	  "[PEM64] p422 lwa: opcd 58, rt/rs 30, ra 0, ds -4 (0xFFFC), xo 2" },
	{ 0xF8610010UL, DEC_64ONLY, "std\t%r3, 16(%r1)",
	  "[PEM64] p496 std: opcd 62, rt/rs 3, ra 1, ds 16 (0x10), xo 0" },
	{ 0xF8010010UL, DEC_64ONLY, "std\t%r0, 16(%r1)",
	  "[PEM64] p496 std: opcd 62, rt/rs 0, ra 1, ds 16 (0x10), xo 0" },
	{ 0xF98D8000UL, DEC_64ONLY, "std\t%r12, -32768(%r13)",
	  "[PEM64] p496 std: opcd 62, rt/rs 12, ra 13, ds -32768 (0x8000), xo 0" },
	{ 0xF821FF91UL, DEC_64ONLY, "stdu\t%r1, -112(%r1)",
	  "[PEM64] p499 stdu: opcd 62, rt/rs 1, ra 1, ds -112 (0xFF90), xo 1" },
	{ 0xF8218001UL, DEC_64ONLY, "stdu\t%r1, -32768(%r1)",
	  "[PEM64] p499 stdu: opcd 62, rt/rs 1, ra 1, ds -32768 (0x8000), xo 1" },
	{ 0xF8C70009UL, DEC_64ONLY, "stdu\t%r6, 8(%r7)",
	  "[PEM64] p499 stdu: opcd 62, rt/rs 6, ra 7, ds 8 (0x8), xo 1" },
	{ 0x7C64282AUL, DEC_64ONLY, "ldx\t%r3, %r4, %r5",
	  "[PEM64] p401 ldx: opcd 31, f1 3, f2 4, f3 5, xo 21, Rc 0" },
	{ 0x7C60282AUL, DEC_64ONLY, "ldx\t%r3, %r0, %r5",
	  "[PEM64] p401 ldx: opcd 31, f1 3, f2 0, f3 5, xo 21, Rc 0" },
	{ 0x7C64286AUL, DEC_64ONLY, "ldux\t%r3, %r4, %r5",
	  "[PEM64] p400 ldux: opcd 31, f1 3, f2 4, f3 5, xo 53, Rc 0" },
	{ 0x7CC742AAUL, DEC_64ONLY, "lwax\t%r6, %r7, %r8",
	  "[PEM64] p425 lwax: opcd 31, f1 6, f2 7, f3 8, xo 341, Rc 0" },
	{ 0x7CC742EAUL, DEC_64ONLY, "lwaux\t%r6, %r7, %r8",
	  "[PEM64] p424 lwaux: opcd 31, f1 6, f2 7, f3 8, xo 373, Rc 0" },
	{ 0x7D2A592AUL, DEC_64ONLY, "stdx\t%r9, %r10, %r11",
	  "[PEM64] p501 stdx: opcd 31, f1 9, f2 10, f3 11, xo 149, Rc 0" },
	{ 0x7D2A596AUL, DEC_64ONLY, "stdux\t%r9, %r10, %r11",
	  "[PEM64] p500 stdux: opcd 31, f1 9, f2 10, f3 11, xo 181, Rc 0" },
	{ 0x7C6020A8UL, DEC_64ONLY, "ldarx\t%r3, %r0, %r4",
	  "[PEM64] p398 ldarx: opcd 31, f1 3, f2 0, f3 4, xo 84, Rc 0" },
	{ 0x7C6021ADUL, DEC_64ONLY, "stdcx.\t%r3, %r0, %r4",
	  "[PEM64] p497 stdcx.: opcd 31, f1 3, f2 0, f3 4, xo 214, Rc 1" },
	{ 0x7D8D71ADUL, DEC_64ONLY, "stdcx.\t%r12, %r13, %r14",
	  "[PEM64] p497 stdcx.: opcd 31, f1 12, f2 13, f3 14, xo 214, Rc 1" },
	{ 0x7C6429D2UL, DEC_64ONLY, "mulld\t%r3, %r4, %r5",
	  "[PEM64] p458 mulld: opcd 31, rt 3, ra 4, rb 5, OE 0, xo 233, Rc 0" },
	{ 0x7FFEE9D3UL, DEC_64ONLY, "mulld.\t%r31, %r30, %r29",
	  "[PEM64] p458 mulld: opcd 31, rt 31, ra 30, rb 29, OE 0, xo 233, Rc 1" },
	{ 0x7CC745D2UL, DEC_64ONLY, "mulldo\t%r6, %r7, %r8",
	  "[PEM64] p458 mulld: opcd 31, rt 6, ra 7, rb 8, OE 1, xo 233, Rc 0" },
	{ 0x7D2A5DD3UL, DEC_64ONLY, "mulldo.\t%r9, %r10, %r11",
	  "[PEM64] p458 mulld: opcd 31, rt 9, ra 10, rb 11, OE 1, xo 233, Rc 1" },
	{ 0x7C642BD2UL, DEC_64ONLY, "divd\t%r3, %r4, %r5",
	  "[PEM64] p344 divd: opcd 31, rt 3, ra 4, rb 5, OE 0, xo 489, Rc 0" },
	{ 0x7FFEEBD3UL, DEC_64ONLY, "divd.\t%r31, %r30, %r29",
	  "[PEM64] p344 divd: opcd 31, rt 31, ra 30, rb 29, OE 0, xo 489, Rc 1" },
	{ 0x7CC747D2UL, DEC_64ONLY, "divdo\t%r6, %r7, %r8",
	  "[PEM64] p344 divd: opcd 31, rt 6, ra 7, rb 8, OE 1, xo 489, Rc 0" },
	{ 0x7D2A5FD3UL, DEC_64ONLY, "divdo.\t%r9, %r10, %r11",
	  "[PEM64] p344 divd: opcd 31, rt 9, ra 10, rb 11, OE 1, xo 489, Rc 1" },
	{ 0x7C642B92UL, DEC_64ONLY, "divdu\t%r3, %r4, %r5",
	  "[PEM64] p345 divdu: opcd 31, rt 3, ra 4, rb 5, OE 0, xo 457, Rc 0" },
	{ 0x7FFEEB93UL, DEC_64ONLY, "divdu.\t%r31, %r30, %r29",
	  "[PEM64] p345 divdu: opcd 31, rt 31, ra 30, rb 29, OE 0, xo 457, Rc 1" },
	{ 0x7CC74792UL, DEC_64ONLY, "divduo\t%r6, %r7, %r8",
	  "[PEM64] p345 divdu: opcd 31, rt 6, ra 7, rb 8, OE 1, xo 457, Rc 0" },
	{ 0x7D2A5F93UL, DEC_64ONLY, "divduo.\t%r9, %r10, %r11",
	  "[PEM64] p345 divdu: opcd 31, rt 9, ra 10, rb 11, OE 1, xo 457, Rc 1" },
	{ 0x7C642892UL, DEC_64ONLY, "mulhd\t%r3, %r4, %r5",
	  "[PEM64] p454 mulhd: opcd 31, f1 3, f2 4, f3 5, xo 73, Rc 0" },
	{ 0x7CC74093UL, DEC_64ONLY, "mulhd.\t%r6, %r7, %r8",
	  "[PEM64] p454 mulhd: opcd 31, f1 6, f2 7, f3 8, xo 73, Rc 1" },
	{ 0x7C642812UL, DEC_64ONLY, "mulhdu\t%r3, %r4, %r5",
	  "[PEM64] p455 mulhdu: opcd 31, f1 3, f2 4, f3 5, xo 9, Rc 0" },
	{ 0x7CC74013UL, DEC_64ONLY, "mulhdu.\t%r6, %r7, %r8",
	  "[PEM64] p455 mulhdu: opcd 31, f1 6, f2 7, f3 8, xo 9, Rc 1" },
	{ 0x7C642836UL, DEC_64ONLY, "sld\t%r4, %r3, %r5",
	  "[PEM64] p484 sld: opcd 31, f1 3, f2 4, f3 5, xo 27, Rc 0" },
	{ 0x7FBEF837UL, DEC_64ONLY, "sld.\t%r30, %r29, %r31",
	  "[PEM64] p484 sld: opcd 31, f1 29, f2 30, f3 31, xo 27, Rc 1" },
	{ 0x7C642C36UL, DEC_64ONLY, "srd\t%r4, %r3, %r5",
	  "[PEM64] p490 srd: opcd 31, f1 3, f2 4, f3 5, xo 539, Rc 0" },
	{ 0x7FBEFC37UL, DEC_64ONLY, "srd.\t%r30, %r29, %r31",
	  "[PEM64] p490 srd: opcd 31, f1 29, f2 30, f3 31, xo 539, Rc 1" },
	{ 0x7C642E34UL, DEC_64ONLY, "srad\t%r4, %r3, %r5",
	  "[PEM64] p486 srad: opcd 31, f1 3, f2 4, f3 5, xo 794, Rc 0" },
	{ 0x7FBEFE35UL, DEC_64ONLY, "srad.\t%r30, %r29, %r31",
	  "[PEM64] p486 srad: opcd 31, f1 29, f2 30, f3 31, xo 794, Rc 1" },
	{ 0x7C6407B4UL, DEC_64ONLY, "extsw\t%r4, %r3",
	  "[PEM64] p355 extsw: opcd 31, f1 3, f2 4, f3 0, xo 986, Rc 0" },
	{ 0x7FFE07B5UL, DEC_64ONLY, "extsw.\t%r30, %r31",
	  "[PEM64] p355 extsw: opcd 31, f1 31, f2 30, f3 0, xo 986, Rc 1" },
	{ 0x7C640074UL, DEC_64ONLY, "cntlzd\t%r4, %r3",
	  "[PEM64] p328 cntlzd: opcd 31, f1 3, f2 4, f3 0, xo 58, Rc 0" },
	{ 0x7FFE0075UL, DEC_64ONLY, "cntlzd.\t%r30, %r31",
	  "[PEM64] p328 cntlzd: opcd 31, f1 31, f2 30, f3 0, xo 58, Rc 1" },
	{ 0x7C640E74UL, DEC_64ONLY, "sradi\t%r4, %r3, 1",
	  "[PEM64] p487 sradi: opcd 31, rs 3, ra 4, sh 1 (sh0:4=1 sh5=0), xo 413, Rc 0" },
	{ 0x7C64FE74UL, DEC_64ONLY, "sradi\t%r4, %r3, 31",
	  "[PEM64] p487 sradi: opcd 31, rs 3, ra 4, sh 31 (sh0:4=31 sh5=0), xo 413, Rc 0" },
	{ 0x7C640676UL, DEC_64ONLY, "sradi\t%r4, %r3, 32",
	  "[PEM64] p487 sradi: opcd 31, rs 3, ra 4, sh 32 (sh0:4=0 sh5=1), xo 413, Rc 0" },
	{ 0x7C64FE77UL, DEC_64ONLY, "sradi.\t%r4, %r3, 63",
	  "[PEM64] p487 sradi: opcd 31, rs 3, ra 4, sh 63 (sh0:4=31 sh5=1), xo 413, Rc 1" },
	{ 0x7FDF0674UL, DEC_64ONLY, "sradi\t%r31, %r30, 0",
	  "[PEM64] p487 sradi: opcd 31, rs 30, ra 31, sh 0 (sh0:4=0 sh5=0), xo 413, Rc 0" },
	{ 0x78640000UL, DEC_64ONLY, "rldicl\t%r4, %r3, 0, 0",
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 0 (field 0), xo 0, Rc 0" },
	{ 0x78640020UL, DEC_64ONLY, "clrldi\t%r4, %r3, 32",
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 32 (field 1), xo 0, Rc 0" },
	{ 0x78640040UL, DEC_64ONLY, "clrldi\t%r4, %r3, 1",
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 1 (field 2), xo 0, Rc 0" },
	{ 0x786407E0UL, DEC_64ONLY, "clrldi\t%r4, %r3, 63",
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 63 (field 63), xo 0, Rc 0" },
	{ 0x78640421UL, DEC_64ONLY, "clrldi.\t%r4, %r3, 48",
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 48 (field 33), xo 0, Rc 1" },
	{ 0x7864F842UL, DEC_64ONLY, "srdi\t%r4, %r3, 1",
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 63 (sh0:4=31 sh5=1), mb/me 1 (field 2), xo 0, Rc 0" },
	{ 0x78640022UL, DEC_64ONLY, "srdi\t%r4, %r3, 32",
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 32 (sh0:4=0 sh5=1), mb/me 32 (field 1), xo 0, Rc 0" },
	{ 0x78640FE0UL, DEC_64ONLY, "srdi\t%r4, %r3, 63",
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 1 (sh0:4=1 sh5=0), mb/me 63 (field 63), xo 0, Rc 0" },
	{ 0x7864F082UL, DEC_64ONLY, "srdi\t%r4, %r3, 2",
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 62 (sh0:4=30 sh5=1), mb/me 2 (field 4), xo 0, Rc 0" },
	{ 0x7864E142UL, DEC_64ONLY, "rldicl\t%r4, %r3, 60, 5",
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 60 (sh0:4=28 sh5=1), mb/me 5 (field 10), xo 0, Rc 0" },
	{ 0x78640800UL, DEC_64ONLY, "rldicl\t%r4, %r3, 1, 0",
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 1 (sh0:4=1 sh5=0), mb/me 0 (field 0), xo 0, Rc 0" },
	{ 0x78640F82UL, DEC_64ONLY, "rldicl\t%r4, %r3, 33, 30",
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 33 (sh0:4=1 sh5=1), mb/me 30 (field 60), xo 0, Rc 0" },
	{ 0x7BFE8B20UL, DEC_64ONLY, "rldicl\t%r30, %r31, 17, 44",
	  "[PEM64] p472 rldicl: opcd 30, rs 31, ra 30, sh 17 (sh0:4=17 sh5=0), mb/me 44 (field 25), xo 0, Rc 0" },
	{ 0x78640FA4UL, DEC_64ONLY, "sldi\t%r4, %r3, 1",
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 1 (sh0:4=1 sh5=0), mb/me 62 (field 61), xo 1, Rc 0" },
	{ 0x78641764UL, DEC_64ONLY, "sldi\t%r4, %r3, 2",
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 2 (sh0:4=2 sh5=0), mb/me 61 (field 59), xo 1, Rc 0" },
	{ 0x786407C6UL, DEC_64ONLY, "sldi\t%r4, %r3, 32",
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 32 (sh0:4=0 sh5=1), mb/me 31 (field 62), xo 1, Rc 0" },
	{ 0x7864F806UL, DEC_64ONLY, "sldi\t%r4, %r3, 63",
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 63 (sh0:4=31 sh5=1), mb/me 0 (field 0), xo 1, Rc 0" },
	{ 0x78641F25UL, DEC_64ONLY, "sldi.\t%r4, %r3, 3",
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 3 (sh0:4=3 sh5=0), mb/me 60 (field 57), xo 1, Rc 1" },
	{ 0x786407A4UL, DEC_64ONLY, "clrrdi\t%r4, %r3, 1",
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 62 (field 61), xo 1, Rc 0" },
	{ 0x78640724UL, DEC_64ONLY, "clrrdi\t%r4, %r3, 3",
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 60 (field 57), xo 1, Rc 0" },
	{ 0x78640004UL, DEC_64ONLY, "clrrdi\t%r4, %r3, 63",
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 0 (field 0), xo 1, Rc 0" },
	{ 0x786407E4UL, DEC_64ONLY, "rldicr\t%r4, %r3, 0, 63",
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 63 (field 63), xo 1, Rc 0" },
	{ 0x78642A84UL, DEC_64ONLY, "rldicr\t%r4, %r3, 5, 10",
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 5 (sh0:4=5 sh5=0), mb/me 10 (field 20), xo 1, Rc 0" },
	{ 0x78640024UL, DEC_64ONLY, "clrrdi\t%r4, %r3, 31",
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 32 (field 1), xo 1, Rc 0" },
	{ 0x78642A88UL, DEC_64ONLY, "rldic\t%r4, %r3, 5, 10",
	  "[PEM64] p471 rldic: opcd 30, rs 3, ra 4, sh 5 (sh0:4=5 sh5=0), mb/me 10 (field 20), xo 2, Rc 0" },
	{ 0x78640CABUL, DEC_64ONLY, "rldic.\t%r4, %r3, 33, 50",
	  "[PEM64] p471 rldic: opcd 30, rs 3, ra 4, sh 33 (sh0:4=1 sh5=1), mb/me 50 (field 37), xo 2, Rc 1" },
	{ 0x7864840CUL, DEC_64ONLY, "rldimi\t%r4, %r3, 16, 16",
	  "[PEM64] p474 rldimi: opcd 30, rs 3, ra 4, sh 16 (sh0:4=16 sh5=0), mb/me 16 (field 32), xo 3, Rc 0" },
	{ 0x786483EFUL, DEC_64ONLY, "rldimi.\t%r4, %r3, 48, 47",
	  "[PEM64] p474 rldimi: opcd 30, rs 3, ra 4, sh 48 (sh0:4=16 sh5=1), mb/me 47 (field 31), xo 3, Rc 1" },
	{ 0x78642810UL, DEC_64ONLY, "rldcl\t%r4, %r3, %r5, 0",
	  "[PEM64] p469 rldcl: opcd 30, rs 3, ra 4, rb 5, mb/me 0 (field 0), xo 8, Rc 0" },
	{ 0x78642FF1UL, DEC_64ONLY, "rldcl.\t%r4, %r3, %r5, 63",
	  "[PEM64] p469 rldcl: opcd 30, rs 3, ra 4, rb 5, mb/me 63 (field 63), xo 8, Rc 1" },
	{ 0x78642A30UL, DEC_64ONLY, "rldcl\t%r4, %r3, %r5, 40",
	  "[PEM64] p469 rldcl: opcd 30, rs 3, ra 4, rb 5, mb/me 40 (field 17), xo 8, Rc 0" },
	{ 0x78642FF2UL, DEC_64ONLY, "rldcr\t%r4, %r3, %r5, 63",
	  "[PEM64] p470 rldcr: opcd 30, rs 3, ra 4, rb 5, mb/me 63 (field 63), xo 9, Rc 0" },
	{ 0x78642813UL, DEC_64ONLY, "rldcr.\t%r4, %r3, %r5, 0",
	  "[PEM64] p470 rldcr: opcd 30, rs 3, ra 4, rb 5, mb/me 0 (field 0), xo 9, Rc 1" },
	{ 0x7C2004ACUL, DEC_64ONLY, "lwsync",
	  "[PEM64] p532 sync: opcd 31, L 1, xo 598" },
	{ 0xFC201E5CUL, DEC_64ONLY, "fctid\t%f1, %f3",
	  "[PEM64] p362 fctid: opcd 63, f1 1, f2 0, f3 3, xo 814, Rc 0" },
	{ 0xFFE0EE5DUL, DEC_64ONLY, "fctid.\t%f31, %f29",
	  "[PEM64] p362 fctid: opcd 63, f1 31, f2 0, f3 29, xo 814, Rc 1" },
	{ 0xFC201E5EUL, DEC_64ONLY, "fctidz\t%f1, %f3",
	  "[PEM64] p363 fctidz: opcd 63, f1 1, f2 0, f3 3, xo 815, Rc 0" },
	{ 0xFFE0EE5FUL, DEC_64ONLY, "fctidz.\t%f31, %f29",
	  "[PEM64] p363 fctidz: opcd 63, f1 31, f2 0, f3 29, xo 815, Rc 1" },
	{ 0xFC201E9CUL, DEC_64ONLY, "fcfid\t%f1, %f3",
	  "[PEM64] p359 fcfid: opcd 63, f1 1, f2 0, f3 3, xo 846, Rc 0" },
	{ 0xFFE0EE9DUL, DEC_64ONLY, "fcfid.\t%f31, %f29",
	  "[PEM64] p359 fcfid: opcd 63, f1 31, f2 0, f3 29, xo 846, Rc 1" },
	{ 0x38640005UL, DEC_BOTH, "addi\t%r3, %r4, 5",
	  "[PEM32] 8-11 addi: opcd 14, rt/rs 3, ra 4, imm 0x5" },
	{ 0x38600005UL, DEC_BOTH, "li\t%r3, 5",
	  "[PEM32] 8-11 addi: opcd 14, rt/rs 3, ra 0, imm 0x5" },
	{ 0x3860FFFFUL, DEC_BOTH, "li\t%r3, -1",
	  "[PEM32] 8-11 addi: opcd 14, rt/rs 3, ra 0, imm 0xFFFF" },
	{ 0x3821FFE0UL, DEC_BOTH, "addi\t%r1, %r1, -32",
	  "[PEM32] 8-11 addi: opcd 14, rt/rs 1, ra 1, imm 0xFFE0" },
	{ 0x3BFE7FFFUL, DEC_BOTH, "addi\t%r31, %r30, 32767",
	  "[PEM32] 8-11 addi: opcd 14, rt/rs 31, ra 30, imm 0x7FFF" },
	{ 0x381F8000UL, DEC_BOTH, "addi\t%r0, %r31, -32768",
	  "[PEM32] 8-11 addi: opcd 14, rt/rs 0, ra 31, imm 0x8000" },
	{ 0x3A208000UL, DEC_BOTH, "li\t%r17, -32768",
	  "[PEM32] 8-11 addi: opcd 14, rt/rs 17, ra 0, imm 0x8000" },
	{ 0x3C600001UL, DEC_BOTH, "lis\t%r3, 1",
	  "[PEM32] 8-14 addis: opcd 15, rt/rs 3, ra 0, imm 0x1" },
	{ 0x3C648000UL, DEC_BOTH, "addis\t%r3, %r4, -32768",
	  "[PEM32] 8-14 addis: opcd 15, rt/rs 3, ra 4, imm 0x8000" },
	{ 0x3D2A1234UL, DEC_BOTH, "addis\t%r9, %r10, 4660",
	  "[PEM32] 8-14 addis: opcd 15, rt/rs 9, ra 10, imm 0x1234" },
	{ 0x3CA0FFFFUL, DEC_BOTH, "lis\t%r5, -1",
	  "[PEM32] 8-14 addis: opcd 15, rt/rs 5, ra 0, imm 0xFFFF" },
	{ 0x30640064UL, DEC_BOTH, "addic\t%r3, %r4, 100",
	  "[PEM32] 8-12 addic: opcd 12, rt/rs 3, ra 4, imm 0x64" },
	{ 0x33E0FFFFUL, DEC_BOTH, "addic\t%r31, %r0, -1",
	  "[PEM32] 8-12 addic: opcd 12, rt/rs 31, ra 0, imm 0xFFFF" },
	{ 0x34A6FFFFUL, DEC_BOTH, "addic.\t%r5, %r6, -1",
	  "[PEM32] 8-13 addic.: opcd 13, rt/rs 5, ra 6, imm 0xFFFF" },
	{ 0x34E87FFFUL, DEC_BOTH, "addic.\t%r7, %r8, 32767",
	  "[PEM32] 8-13 addic.: opcd 13, rt/rs 7, ra 8, imm 0x7FFF" },
	{ 0x2064FFFFUL, DEC_BOTH, "subfic\t%r3, %r4, -1",
	  "[PEM32] 8-195 subfic: opcd 8, rt/rs 3, ra 4, imm 0xFFFF" },
	{ 0x23DD0000UL, DEC_BOTH, "subfic\t%r30, %r29, 0",
	  "[PEM32] 8-195 subfic: opcd 8, rt/rs 30, ra 29, imm 0x0" },
	{ 0x1C64000AUL, DEC_BOTH, "mulli\t%r3, %r4, 10",
	  "[PEM32] 8-146 mulli: opcd 7, rt/rs 3, ra 4, imm 0xA" },
	{ 0x1D8D8000UL, DEC_BOTH, "mulli\t%r12, %r13, -32768",
	  "[PEM32] 8-146 mulli: opcd 7, rt/rs 12, ra 13, imm 0x8000" },
	{ 0x60831234UL, DEC_BOTH, "ori\t%r3, %r4, 4660",
	  "[PEM32] 8-153 ori: opcd 24, rt/rs 4, ra 3, imm 0x1234" },
	{ 0x60000000UL, DEC_BOTH, "nop",
	  "[PEM32] 8-153 ori: opcd 24, rt/rs 0, ra 0, imm 0x0" },
	{ 0x60000001UL, DEC_BOTH, "ori\t%r0, %r0, 1",
	  "[PEM32] 8-153 ori: opcd 24, rt/rs 0, ra 0, imm 0x1" },
	{ 0x60630000UL, DEC_BOTH, "ori\t%r3, %r3, 0",
	  "[PEM32] 8-153 ori: opcd 24, rt/rs 3, ra 3, imm 0x0" },
	{ 0x60030000UL, DEC_BOTH, "ori\t%r3, %r0, 0",
	  "[PEM32] 8-153 ori: opcd 24, rt/rs 0, ra 3, imm 0x0" },
	{ 0x60600000UL, DEC_BOTH, "ori\t%r0, %r3, 0",
	  "[PEM32] 8-153 ori: opcd 24, rt/rs 3, ra 0, imm 0x0" },
	{ 0x6295FFFFUL, DEC_BOTH, "ori\t%r21, %r20, 65535",
	  "[PEM32] 8-153 ori: opcd 24, rt/rs 20, ra 21, imm 0xFFFF" },
	{ 0x64838000UL, DEC_BOTH, "oris\t%r3, %r4, 32768",
	  "[PEM32] 8-154 oris: opcd 25, rt/rs 4, ra 3, imm 0x8000" },
	{ 0x6529FFFFUL, DEC_BOTH, "oris\t%r9, %r9, 65535",
	  "[PEM32] 8-154 oris: opcd 25, rt/rs 9, ra 9, imm 0xFFFF" },
	{ 0x68A600FFUL, DEC_BOTH, "xori\t%r6, %r5, 255",
	  "[PEM32] 8-205 xori: opcd 26, rt/rs 5, ra 6, imm 0xFF" },
	{ 0x6CE80100UL, DEC_BOTH, "xoris\t%r8, %r7, 256",
	  "[PEM32] 8-206 xoris: opcd 27, rt/rs 7, ra 8, imm 0x100" },
	{ 0x706400FFUL, DEC_BOTH, "andi.\t%r4, %r3, 255",
	  "[PEM32] 8-19 andi.: opcd 28, rt/rs 3, ra 4, imm 0xFF" },
	{ 0x73FEFFFFUL, DEC_BOTH, "andi.\t%r30, %r31, 65535",
	  "[PEM32] 8-19 andi.: opcd 28, rt/rs 31, ra 30, imm 0xFFFF" },
	{ 0x74640001UL, DEC_BOTH, "andis.\t%r4, %r3, 1",
	  "[PEM32] 8-20 andis.: opcd 29, rt/rs 3, ra 4, imm 0x1" },
	{ 0x74018000UL, DEC_BOTH, "andis.\t%r1, %r0, 32768",
	  "[PEM32] 8-20 andis.: opcd 29, rt/rs 0, ra 1, imm 0x8000" },
	{ 0x2C030000UL, DEC_BOTH, "cmpwi\t%r3, 0",
	  "[PEM32] 8-29 cmpi: opcd 11, crfD 0, L 0, ra 3, imm 0x0" },
	{ 0x2C83FFFFUL, DEC_BOTH, "cmpwi\t%cr1, %r3, -1",
	  "[PEM32] 8-29 cmpi: opcd 11, crfD 1, L 0, ra 3, imm 0xFFFF" },
	{ 0x2F9F8000UL, DEC_BOTH, "cmpwi\t%cr7, %r31, -32768",
	  "[PEM32] 8-29 cmpi: opcd 11, crfD 7, L 0, ra 31, imm 0x8000" },
	{ 0x2C047FFFUL, DEC_BOTH, "cmpwi\t%r4, 32767",
	  "[PEM32] 8-29 cmpi: opcd 11, crfD 0, L 0, ra 4, imm 0x7FFF" },
	{ 0x2803FFFFUL, DEC_BOTH, "cmplwi\t%r3, 65535",
	  "[PEM32] 8-31 cmpli: opcd 10, crfD 0, L 0, ra 3, imm 0xFFFF" },
	{ 0x2B09000AUL, DEC_BOTH, "cmplwi\t%cr6, %r9, 10",
	  "[PEM32] 8-31 cmpli: opcd 10, crfD 6, L 0, ra 9, imm 0xA" },
	{ 0x7C032000UL, DEC_BOTH, "cmpw\t%r3, %r4",
	  "[PEM32] 8-28 cmp: opcd 31, crfD 0, L 0, ra 3, rb 4, xo 0" },
	{ 0x7D032000UL, DEC_BOTH, "cmpw\t%cr2, %r3, %r4",
	  "[PEM32] 8-28 cmp: opcd 31, crfD 2, L 0, ra 3, rb 4, xo 0" },
	{ 0x7F9EF800UL, DEC_BOTH, "cmpw\t%cr7, %r30, %r31",
	  "[PEM32] 8-28 cmp: opcd 31, crfD 7, L 0, ra 30, rb 31, xo 0" },
	{ 0x7C032040UL, DEC_BOTH, "cmplw\t%r3, %r4",
	  "[PEM32] 8-30 cmpl: opcd 31, crfD 0, L 0, ra 3, rb 4, xo 32" },
	{ 0x7C853040UL, DEC_BOTH, "cmplw\t%cr1, %r5, %r6",
	  "[PEM32] 8-30 cmpl: opcd 31, crfD 1, L 0, ra 5, rb 6, xo 32" },
	{ 0x0FE30000UL, DEC_BOTH, "twi\t31, %r3, 0",
	  "[PEM32] 8-203 twi: opcd 3, rt/rs 31, ra 3, imm 0x0" },
	{ 0x0C85FFFEUL, DEC_BOTH, "twi\t4, %r5, -2",
	  "[PEM32] 8-203 twi: opcd 3, rt/rs 4, ra 5, imm 0xFFFE" },
	{ 0x7FE00008UL, DEC_BOTH, "trap",
	  "[PEM32] 8-202 tw: opcd 31, f1 31, f2 0, f3 0, xo 4, Rc 0" },
	{ 0x7C832808UL, DEC_BOTH, "tw\t4, %r3, %r5",
	  "[PEM32] 8-202 tw: opcd 31, f1 4, f2 3, f3 5, xo 4, Rc 0" },
	{ 0x7FE00808UL, DEC_BOTH, "tw\t31, %r0, %r1",
	  "[PEM32] 8-202 tw: opcd 31, f1 31, f2 0, f3 1, xo 4, Rc 0" },
	{ 0x7FC00008UL, DEC_BOTH, "tw\t30, %r0, %r0",
	  "[PEM32] 8-202 tw: opcd 31, f1 30, f2 0, f3 0, xo 4, Rc 0" },
	{ 0x7FE10008UL, DEC_BOTH, "tw\t31, %r1, %r0",
	  "[PEM32] 8-202 tw: opcd 31, f1 31, f2 1, f3 0, xo 4, Rc 0" },
	{ 0x80640008UL, DEC_BOTH, "lwz\t%r3, 8(%r4)",
	  "[PEM32] 8-117 lwz: opcd 32, rt/rs 3, ra 4, imm 0x8" },
	{ 0x80600008UL, DEC_BOTH, "lwz\t%r3, 8(%r0)",
	  "[PEM32] 8-117 lwz: opcd 32, rt/rs 3, ra 0, imm 0x8" },
	{ 0x83E1FFFCUL, DEC_BOTH, "lwz\t%r31, -4(%r1)",
	  "[PEM32] 8-117 lwz: opcd 32, rt/rs 31, ra 1, imm 0xFFFC" },
	{ 0x801F7FFFUL, DEC_BOTH, "lwz\t%r0, 32767(%r31)",
	  "[PEM32] 8-117 lwz: opcd 32, rt/rs 0, ra 31, imm 0x7FFF" },
	{ 0x80A68000UL, DEC_BOTH, "lwz\t%r5, -32768(%r6)",
	  "[PEM32] 8-117 lwz: opcd 32, rt/rs 5, ra 6, imm 0x8000" },
	{ 0x84640008UL, DEC_BOTH, "lwzu\t%r3, 8(%r4)",
	  "[PEM32] 8-118 lwzu: opcd 33, rt/rs 3, ra 4, imm 0x8" },
	{ 0x8521FFF0UL, DEC_BOTH, "lwzu\t%r9, -16(%r1)",
	  "[PEM32] 8-118 lwzu: opcd 33, rt/rs 9, ra 1, imm 0xFFF0" },
	{ 0x88640001UL, DEC_BOTH, "lbz\t%r3, 1(%r4)",
	  "[PEM32] 8-91 lbz: opcd 34, rt/rs 3, ra 4, imm 0x1" },
	{ 0x89800000UL, DEC_BOTH, "lbz\t%r12, 0(%r0)",
	  "[PEM32] 8-91 lbz: opcd 34, rt/rs 12, ra 0, imm 0x0" },
	{ 0x8C640001UL, DEC_BOTH, "lbzu\t%r3, 1(%r4)",
	  "[PEM32] 8-92 lbzu: opcd 35, rt/rs 3, ra 4, imm 0x1" },
	{ 0x90640008UL, DEC_BOTH, "stw\t%r3, 8(%r4)",
	  "[PEM32] 8-185 stw: opcd 36, rt/rs 3, ra 4, imm 0x8" },
	{ 0x93E1000CUL, DEC_BOTH, "stw\t%r31, 12(%r1)",
	  "[PEM32] 8-185 stw: opcd 36, rt/rs 31, ra 1, imm 0xC" },
	{ 0x90000000UL, DEC_BOTH, "stw\t%r0, 0(%r0)",
	  "[PEM32] 8-185 stw: opcd 36, rt/rs 0, ra 0, imm 0x0" },
	{ 0x9421FFF0UL, DEC_BOTH, "stwu\t%r1, -16(%r1)",
	  "[PEM32] 8-189 stwu: opcd 37, rt/rs 1, ra 1, imm 0xFFF0" },
	{ 0x94218000UL, DEC_BOTH, "stwu\t%r1, -32768(%r1)",
	  "[PEM32] 8-189 stwu: opcd 37, rt/rs 1, ra 1, imm 0x8000" },
	{ 0x97DD0004UL, DEC_BOTH, "stwu\t%r30, 4(%r29)",
	  "[PEM32] 8-189 stwu: opcd 37, rt/rs 30, ra 29, imm 0x4" },
	{ 0x98640005UL, DEC_BOTH, "stb\t%r3, 5(%r4)",
	  "[PEM32] 8-164 stb: opcd 38, rt/rs 3, ra 4, imm 0x5" },
	{ 0x9C640005UL, DEC_BOTH, "stbu\t%r3, 5(%r4)",
	  "[PEM32] 8-165 stbu: opcd 39, rt/rs 3, ra 4, imm 0x5" },
	{ 0xA0640002UL, DEC_BOTH, "lhz\t%r3, 2(%r4)",
	  "[PEM32] 8-108 lhz: opcd 40, rt/rs 3, ra 4, imm 0x2" },
	{ 0xA0E8FFFEUL, DEC_BOTH, "lhz\t%r7, -2(%r8)",
	  "[PEM32] 8-108 lhz: opcd 40, rt/rs 7, ra 8, imm 0xFFFE" },
	{ 0xA4640002UL, DEC_BOTH, "lhzu\t%r3, 2(%r4)",
	  "[PEM32] 8-109 lhzu: opcd 41, rt/rs 3, ra 4, imm 0x2" },
	{ 0xA8640006UL, DEC_BOTH, "lha\t%r3, 6(%r4)",
	  "[PEM32] 8-103 lha: opcd 42, rt/rs 3, ra 4, imm 0x6" },
	{ 0xAC640006UL, DEC_BOTH, "lhau\t%r3, 6(%r4)",
	  "[PEM32] 8-104 lhau: opcd 43, rt/rs 3, ra 4, imm 0x6" },
	{ 0xB0640006UL, DEC_BOTH, "sth\t%r3, 6(%r4)",
	  "[PEM32] 8-177 sth: opcd 44, rt/rs 3, ra 4, imm 0x6" },
	{ 0xB4640006UL, DEC_BOTH, "sthu\t%r3, 6(%r4)",
	  "[PEM32] 8-179 sthu: opcd 45, rt/rs 3, ra 4, imm 0x6" },
	{ 0xC0230008UL, DEC_BOTH, "lfs\t%f1, 8(%r3)",
	  "[PEM32] 8-99 lfs: opcd 48, rt/rs 1, ra 3, imm 0x8" },
	{ 0xC3E0FFF8UL, DEC_BOTH, "lfs\t%f31, -8(%r0)",
	  "[PEM32] 8-99 lfs: opcd 48, rt/rs 31, ra 0, imm 0xFFF8" },
	{ 0xC4430008UL, DEC_BOTH, "lfsu\t%f2, 8(%r3)",
	  "[PEM32] 8-100 lfsu: opcd 49, rt/rs 2, ra 3, imm 0x8" },
	{ 0xC8230010UL, DEC_BOTH, "lfd\t%f1, 16(%r3)",
	  "[PEM32] 8-95 lfd: opcd 50, rt/rs 1, ra 3, imm 0x10" },
	{ 0xC8018000UL, DEC_BOTH, "lfd\t%f0, -32768(%r1)",
	  "[PEM32] 8-95 lfd: opcd 50, rt/rs 0, ra 1, imm 0x8000" },
	{ 0xCC640018UL, DEC_BOTH, "lfdu\t%f3, 24(%r4)",
	  "[PEM32] 8-96 lfdu: opcd 51, rt/rs 3, ra 4, imm 0x18" },
	{ 0xD0230008UL, DEC_BOTH, "stfs\t%f1, 8(%r3)",
	  "[PEM32] 8-173 stfs: opcd 52, rt/rs 1, ra 3, imm 0x8" },
	{ 0xD443FFFCUL, DEC_BOTH, "stfsu\t%f2, -4(%r3)",
	  "[PEM32] 8-174 stfsu: opcd 53, rt/rs 2, ra 3, imm 0xFFFC" },
	{ 0xD8230010UL, DEC_BOTH, "stfd\t%f1, 16(%r3)",
	  "[PEM32] 8-168 stfd: opcd 54, rt/rs 1, ra 3, imm 0x10" },
	{ 0xDBDF7FFFUL, DEC_BOTH, "stfd\t%f30, 32767(%r31)",
	  "[PEM32] 8-168 stfd: opcd 54, rt/rs 30, ra 31, imm 0x7FFF" },
	{ 0xDCA6FFF8UL, DEC_BOTH, "stfdu\t%f5, -8(%r6)",
	  "[PEM32] 8-169 stfdu: opcd 55, rt/rs 5, ra 6, imm 0xFFF8" },
	{ 0x7C64282EUL, DEC_BOTH, "lwzx\t%r3, %r4, %r5",
	  "[PEM32] 8-120 lwzx: opcd 31, f1 3, f2 4, f3 5, xo 23, Rc 0" },
	{ 0x7FE0F02EUL, DEC_BOTH, "lwzx\t%r31, %r0, %r30",
	  "[PEM32] 8-120 lwzx: opcd 31, f1 31, f2 0, f3 30, xo 23, Rc 0" },
	{ 0x7C64286EUL, DEC_BOTH, "lwzux\t%r3, %r4, %r5",
	  "[PEM32] 8-119 lwzux: opcd 31, f1 3, f2 4, f3 5, xo 55, Rc 0" },
	{ 0x7CC740AEUL, DEC_BOTH, "lbzx\t%r6, %r7, %r8",
	  "[PEM32] 8-94 lbzx: opcd 31, f1 6, f2 7, f3 8, xo 87, Rc 0" },
	{ 0x7CC740EEUL, DEC_BOTH, "lbzux\t%r6, %r7, %r8",
	  "[PEM32] 8-93 lbzux: opcd 31, f1 6, f2 7, f3 8, xo 119, Rc 0" },
	{ 0x7D2A5A2EUL, DEC_BOTH, "lhzx\t%r9, %r10, %r11",
	  "[PEM32] 8-111 lhzx: opcd 31, f1 9, f2 10, f3 11, xo 279, Rc 0" },
	{ 0x7D2A5A6EUL, DEC_BOTH, "lhzux\t%r9, %r10, %r11",
	  "[PEM32] 8-110 lhzux: opcd 31, f1 9, f2 10, f3 11, xo 311, Rc 0" },
	{ 0x7D8D72AEUL, DEC_BOTH, "lhax\t%r12, %r13, %r14",
	  "[PEM32] 8-106 lhax: opcd 31, f1 12, f2 13, f3 14, xo 343, Rc 0" },
	{ 0x7D8D72EEUL, DEC_BOTH, "lhaux\t%r12, %r13, %r14",
	  "[PEM32] 8-105 lhaux: opcd 31, f1 12, f2 13, f3 14, xo 375, Rc 0" },
	{ 0x7C64292EUL, DEC_BOTH, "stwx\t%r3, %r4, %r5",
	  "[PEM32] 8-191 stwx: opcd 31, f1 3, f2 4, f3 5, xo 151, Rc 0" },
	{ 0x7C64296EUL, DEC_BOTH, "stwux\t%r3, %r4, %r5",
	  "[PEM32] 8-190 stwux: opcd 31, f1 3, f2 4, f3 5, xo 183, Rc 0" },
	{ 0x7CC741AEUL, DEC_BOTH, "stbx\t%r6, %r7, %r8",
	  "[PEM32] 8-167 stbx: opcd 31, f1 6, f2 7, f3 8, xo 215, Rc 0" },
	{ 0x7CC741EEUL, DEC_BOTH, "stbux\t%r6, %r7, %r8",
	  "[PEM32] 8-166 stbux: opcd 31, f1 6, f2 7, f3 8, xo 247, Rc 0" },
	{ 0x7D2A5B2EUL, DEC_BOTH, "sthx\t%r9, %r10, %r11",
	  "[PEM32] 8-181 sthx: opcd 31, f1 9, f2 10, f3 11, xo 407, Rc 0" },
	{ 0x7D2A5B6EUL, DEC_BOTH, "sthux\t%r9, %r10, %r11",
	  "[PEM32] 8-180 sthux: opcd 31, f1 9, f2 10, f3 11, xo 439, Rc 0" },
	{ 0x7DF08C2CUL, DEC_BOTH, "lwbrx\t%r15, %r16, %r17",
	  "[PEM32] 8-116 lwbrx: opcd 31, f1 15, f2 16, f3 17, xo 534, Rc 0" },
	{ 0x7DF08E2CUL, DEC_BOTH, "lhbrx\t%r15, %r16, %r17",
	  "[PEM32] 8-107 lhbrx: opcd 31, f1 15, f2 16, f3 17, xo 790, Rc 0" },
	{ 0x7E53A52CUL, DEC_BOTH, "stwbrx\t%r18, %r19, %r20",
	  "[PEM32] 8-186 stwbrx: opcd 31, f1 18, f2 19, f3 20, xo 662, Rc 0" },
	{ 0x7E53A72CUL, DEC_BOTH, "sthbrx\t%r18, %r19, %r20",
	  "[PEM32] 8-178 sthbrx: opcd 31, f1 18, f2 19, f3 20, xo 918, Rc 0" },
	{ 0x7C602028UL, DEC_BOTH, "lwarx\t%r3, %r0, %r4",
	  "[PEM32] 8-115 lwarx: opcd 31, f1 3, f2 0, f3 4, xo 20, Rc 0" },
	{ 0x7C652028UL, DEC_BOTH, "lwarx\t%r3, %r5, %r4",
	  "[PEM32] 8-115 lwarx: opcd 31, f1 3, f2 5, f3 4, xo 20, Rc 0" },
	{ 0x7C60212DUL, DEC_BOTH, "stwcx.\t%r3, %r0, %r4",
	  "[PEM32] 8-187 stwcx.: opcd 31, f1 3, f2 0, f3 4, xo 150, Rc 1" },
	{ 0x7FFEE92DUL, DEC_BOTH, "stwcx.\t%r31, %r30, %r29",
	  "[PEM32] 8-187 stwcx.: opcd 31, f1 31, f2 30, f3 29, xo 150, Rc 1" },
	{ 0x7C23242EUL, DEC_BOTH, "lfsx\t%f1, %r3, %r4",
	  "[PEM32] 8-102 lfsx: opcd 31, f1 1, f2 3, f3 4, xo 535, Rc 0" },
	{ 0x7C23246EUL, DEC_BOTH, "lfsux\t%f1, %r3, %r4",
	  "[PEM32] 8-101 lfsux: opcd 31, f1 1, f2 3, f3 4, xo 567, Rc 0" },
	{ 0x7C402CAEUL, DEC_BOTH, "lfdx\t%f2, %r0, %r5",
	  "[PEM32] 8-98 lfdx: opcd 31, f1 2, f2 0, f3 5, xo 599, Rc 0" },
	{ 0x7C432CEEUL, DEC_BOTH, "lfdux\t%f2, %r3, %r5",
	  "[PEM32] 8-97 lfdux: opcd 31, f1 2, f2 3, f3 5, xo 631, Rc 0" },
	{ 0x7C663D2EUL, DEC_BOTH, "stfsx\t%f3, %r6, %r7",
	  "[PEM32] 8-176 stfsx: opcd 31, f1 3, f2 6, f3 7, xo 663, Rc 0" },
	{ 0x7C663D6EUL, DEC_BOTH, "stfsux\t%f3, %r6, %r7",
	  "[PEM32] 8-175 stfsux: opcd 31, f1 3, f2 6, f3 7, xo 695, Rc 0" },
	{ 0x7C884DAEUL, DEC_BOTH, "stfdx\t%f4, %r8, %r9",
	  "[PEM32] 8-171 stfdx: opcd 31, f1 4, f2 8, f3 9, xo 727, Rc 0" },
	{ 0x7C884DEEUL, DEC_BOTH, "stfdux\t%f4, %r8, %r9",
	  "[PEM32] 8-170 stfdux: opcd 31, f1 4, f2 8, f3 9, xo 759, Rc 0" },
	{ 0x7CAA5FAEUL, DEC_BOTH, "stfiwx\t%f5, %r10, %r11",
	  "[PEM32] 8-172 stfiwx: opcd 31, f1 5, f2 10, f3 11, xo 983, Rc 0" },
	{ 0x7C642A14UL, DEC_BOTH, "add\t%r3, %r4, %r5",
	  "[PEM32] 8-8 add: opcd 31, rt 3, ra 4, rb 5, OE 0, xo 266, Rc 0" },
	{ 0x7FFEEA15UL, DEC_BOTH, "add.\t%r31, %r30, %r29",
	  "[PEM32] 8-8 add: opcd 31, rt 31, ra 30, rb 29, OE 0, xo 266, Rc 1" },
	{ 0x7CC74614UL, DEC_BOTH, "addo\t%r6, %r7, %r8",
	  "[PEM32] 8-8 add: opcd 31, rt 6, ra 7, rb 8, OE 1, xo 266, Rc 0" },
	{ 0x7D2A5E15UL, DEC_BOTH, "addo.\t%r9, %r10, %r11",
	  "[PEM32] 8-8 add: opcd 31, rt 9, ra 10, rb 11, OE 1, xo 266, Rc 1" },
	{ 0x7C642814UL, DEC_BOTH, "addc\t%r3, %r4, %r5",
	  "[PEM32] 8-9 addc: opcd 31, rt 3, ra 4, rb 5, OE 0, xo 10, Rc 0" },
	{ 0x7FFEE815UL, DEC_BOTH, "addc.\t%r31, %r30, %r29",
	  "[PEM32] 8-9 addc: opcd 31, rt 31, ra 30, rb 29, OE 0, xo 10, Rc 1" },
	{ 0x7CC74414UL, DEC_BOTH, "addco\t%r6, %r7, %r8",
	  "[PEM32] 8-9 addc: opcd 31, rt 6, ra 7, rb 8, OE 1, xo 10, Rc 0" },
	{ 0x7D2A5C15UL, DEC_BOTH, "addco.\t%r9, %r10, %r11",
	  "[PEM32] 8-9 addc: opcd 31, rt 9, ra 10, rb 11, OE 1, xo 10, Rc 1" },
	{ 0x7C642914UL, DEC_BOTH, "adde\t%r3, %r4, %r5",
	  "[PEM32] 8-10 adde: opcd 31, rt 3, ra 4, rb 5, OE 0, xo 138, Rc 0" },
	{ 0x7FFEE915UL, DEC_BOTH, "adde.\t%r31, %r30, %r29",
	  "[PEM32] 8-10 adde: opcd 31, rt 31, ra 30, rb 29, OE 0, xo 138, Rc 1" },
	{ 0x7CC74514UL, DEC_BOTH, "addeo\t%r6, %r7, %r8",
	  "[PEM32] 8-10 adde: opcd 31, rt 6, ra 7, rb 8, OE 1, xo 138, Rc 0" },
	{ 0x7D2A5D15UL, DEC_BOTH, "addeo.\t%r9, %r10, %r11",
	  "[PEM32] 8-10 adde: opcd 31, rt 9, ra 10, rb 11, OE 1, xo 138, Rc 1" },
	{ 0x7C642850UL, DEC_BOTH, "subf\t%r3, %r4, %r5",
	  "[PEM32] 8-192 subf: opcd 31, rt 3, ra 4, rb 5, OE 0, xo 40, Rc 0" },
	{ 0x7FFEE851UL, DEC_BOTH, "subf.\t%r31, %r30, %r29",
	  "[PEM32] 8-192 subf: opcd 31, rt 31, ra 30, rb 29, OE 0, xo 40, Rc 1" },
	{ 0x7CC74450UL, DEC_BOTH, "subfo\t%r6, %r7, %r8",
	  "[PEM32] 8-192 subf: opcd 31, rt 6, ra 7, rb 8, OE 1, xo 40, Rc 0" },
	{ 0x7D2A5C51UL, DEC_BOTH, "subfo.\t%r9, %r10, %r11",
	  "[PEM32] 8-192 subf: opcd 31, rt 9, ra 10, rb 11, OE 1, xo 40, Rc 1" },
	{ 0x7C642810UL, DEC_BOTH, "subfc\t%r3, %r4, %r5",
	  "[PEM32] 8-193 subfc: opcd 31, rt 3, ra 4, rb 5, OE 0, xo 8, Rc 0" },
	{ 0x7FFEE811UL, DEC_BOTH, "subfc.\t%r31, %r30, %r29",
	  "[PEM32] 8-193 subfc: opcd 31, rt 31, ra 30, rb 29, OE 0, xo 8, Rc 1" },
	{ 0x7CC74410UL, DEC_BOTH, "subfco\t%r6, %r7, %r8",
	  "[PEM32] 8-193 subfc: opcd 31, rt 6, ra 7, rb 8, OE 1, xo 8, Rc 0" },
	{ 0x7D2A5C11UL, DEC_BOTH, "subfco.\t%r9, %r10, %r11",
	  "[PEM32] 8-193 subfc: opcd 31, rt 9, ra 10, rb 11, OE 1, xo 8, Rc 1" },
	{ 0x7C642910UL, DEC_BOTH, "subfe\t%r3, %r4, %r5",
	  "[PEM32] 8-194 subfe: opcd 31, rt 3, ra 4, rb 5, OE 0, xo 136, Rc 0" },
	{ 0x7FFEE911UL, DEC_BOTH, "subfe.\t%r31, %r30, %r29",
	  "[PEM32] 8-194 subfe: opcd 31, rt 31, ra 30, rb 29, OE 0, xo 136, Rc 1" },
	{ 0x7CC74510UL, DEC_BOTH, "subfeo\t%r6, %r7, %r8",
	  "[PEM32] 8-194 subfe: opcd 31, rt 6, ra 7, rb 8, OE 1, xo 136, Rc 0" },
	{ 0x7D2A5D11UL, DEC_BOTH, "subfeo.\t%r9, %r10, %r11",
	  "[PEM32] 8-194 subfe: opcd 31, rt 9, ra 10, rb 11, OE 1, xo 136, Rc 1" },
	{ 0x7C6429D6UL, DEC_BOTH, "mullw\t%r3, %r4, %r5",
	  "[PEM32] 8-147 mullw: opcd 31, rt 3, ra 4, rb 5, OE 0, xo 235, Rc 0" },
	{ 0x7FFEE9D7UL, DEC_BOTH, "mullw.\t%r31, %r30, %r29",
	  "[PEM32] 8-147 mullw: opcd 31, rt 31, ra 30, rb 29, OE 0, xo 235, Rc 1" },
	{ 0x7CC745D6UL, DEC_BOTH, "mullwo\t%r6, %r7, %r8",
	  "[PEM32] 8-147 mullw: opcd 31, rt 6, ra 7, rb 8, OE 1, xo 235, Rc 0" },
	{ 0x7D2A5DD7UL, DEC_BOTH, "mullwo.\t%r9, %r10, %r11",
	  "[PEM32] 8-147 mullw: opcd 31, rt 9, ra 10, rb 11, OE 1, xo 235, Rc 1" },
	{ 0x7C642BD6UL, DEC_BOTH, "divw\t%r3, %r4, %r5",
	  "[PEM32] 8-48 divw: opcd 31, rt 3, ra 4, rb 5, OE 0, xo 491, Rc 0" },
	{ 0x7FFEEBD7UL, DEC_BOTH, "divw.\t%r31, %r30, %r29",
	  "[PEM32] 8-48 divw: opcd 31, rt 31, ra 30, rb 29, OE 0, xo 491, Rc 1" },
	{ 0x7CC747D6UL, DEC_BOTH, "divwo\t%r6, %r7, %r8",
	  "[PEM32] 8-48 divw: opcd 31, rt 6, ra 7, rb 8, OE 1, xo 491, Rc 0" },
	{ 0x7D2A5FD7UL, DEC_BOTH, "divwo.\t%r9, %r10, %r11",
	  "[PEM32] 8-48 divw: opcd 31, rt 9, ra 10, rb 11, OE 1, xo 491, Rc 1" },
	{ 0x7C642B96UL, DEC_BOTH, "divwu\t%r3, %r4, %r5",
	  "[PEM32] 8-49 divwu: opcd 31, rt 3, ra 4, rb 5, OE 0, xo 459, Rc 0" },
	{ 0x7FFEEB97UL, DEC_BOTH, "divwu.\t%r31, %r30, %r29",
	  "[PEM32] 8-49 divwu: opcd 31, rt 31, ra 30, rb 29, OE 0, xo 459, Rc 1" },
	{ 0x7CC74796UL, DEC_BOTH, "divwuo\t%r6, %r7, %r8",
	  "[PEM32] 8-49 divwu: opcd 31, rt 6, ra 7, rb 8, OE 1, xo 459, Rc 0" },
	{ 0x7D2A5F97UL, DEC_BOTH, "divwuo.\t%r9, %r10, %r11",
	  "[PEM32] 8-49 divwu: opcd 31, rt 9, ra 10, rb 11, OE 1, xo 459, Rc 1" },
	{ 0x7C640194UL, DEC_BOTH, "addze\t%r3, %r4",
	  "[PEM32] 8-16 addze: opcd 31, rt 3, ra 4, rb 0, OE 0, xo 202, Rc 0" },
	{ 0x7FFE0195UL, DEC_BOTH, "addze.\t%r31, %r30",
	  "[PEM32] 8-16 addze: opcd 31, rt 31, ra 30, rb 0, OE 0, xo 202, Rc 1" },
	{ 0x7CA60594UL, DEC_BOTH, "addzeo\t%r5, %r6",
	  "[PEM32] 8-16 addze: opcd 31, rt 5, ra 6, rb 0, OE 1, xo 202, Rc 0" },
	{ 0x7CE80595UL, DEC_BOTH, "addzeo.\t%r7, %r8",
	  "[PEM32] 8-16 addze: opcd 31, rt 7, ra 8, rb 0, OE 1, xo 202, Rc 1" },
	{ 0x7C6401D4UL, DEC_BOTH, "addme\t%r3, %r4",
	  "[PEM32] 8-15 addme: opcd 31, rt 3, ra 4, rb 0, OE 0, xo 234, Rc 0" },
	{ 0x7FFE01D5UL, DEC_BOTH, "addme.\t%r31, %r30",
	  "[PEM32] 8-15 addme: opcd 31, rt 31, ra 30, rb 0, OE 0, xo 234, Rc 1" },
	{ 0x7CA605D4UL, DEC_BOTH, "addmeo\t%r5, %r6",
	  "[PEM32] 8-15 addme: opcd 31, rt 5, ra 6, rb 0, OE 1, xo 234, Rc 0" },
	{ 0x7CE805D5UL, DEC_BOTH, "addmeo.\t%r7, %r8",
	  "[PEM32] 8-15 addme: opcd 31, rt 7, ra 8, rb 0, OE 1, xo 234, Rc 1" },
	{ 0x7C640190UL, DEC_BOTH, "subfze\t%r3, %r4",
	  "[PEM32] 8-197 subfze: opcd 31, rt 3, ra 4, rb 0, OE 0, xo 200, Rc 0" },
	{ 0x7FFE0191UL, DEC_BOTH, "subfze.\t%r31, %r30",
	  "[PEM32] 8-197 subfze: opcd 31, rt 31, ra 30, rb 0, OE 0, xo 200, Rc 1" },
	{ 0x7CA60590UL, DEC_BOTH, "subfzeo\t%r5, %r6",
	  "[PEM32] 8-197 subfze: opcd 31, rt 5, ra 6, rb 0, OE 1, xo 200, Rc 0" },
	{ 0x7CE80591UL, DEC_BOTH, "subfzeo.\t%r7, %r8",
	  "[PEM32] 8-197 subfze: opcd 31, rt 7, ra 8, rb 0, OE 1, xo 200, Rc 1" },
	{ 0x7C6401D0UL, DEC_BOTH, "subfme\t%r3, %r4",
	  "[PEM32] 8-196 subfme: opcd 31, rt 3, ra 4, rb 0, OE 0, xo 232, Rc 0" },
	{ 0x7FFE01D1UL, DEC_BOTH, "subfme.\t%r31, %r30",
	  "[PEM32] 8-196 subfme: opcd 31, rt 31, ra 30, rb 0, OE 0, xo 232, Rc 1" },
	{ 0x7CA605D0UL, DEC_BOTH, "subfmeo\t%r5, %r6",
	  "[PEM32] 8-196 subfme: opcd 31, rt 5, ra 6, rb 0, OE 1, xo 232, Rc 0" },
	{ 0x7CE805D1UL, DEC_BOTH, "subfmeo.\t%r7, %r8",
	  "[PEM32] 8-196 subfme: opcd 31, rt 7, ra 8, rb 0, OE 1, xo 232, Rc 1" },
	{ 0x7C6400D0UL, DEC_BOTH, "neg\t%r3, %r4",
	  "[PEM32] 8-149 neg: opcd 31, rt 3, ra 4, rb 0, OE 0, xo 104, Rc 0" },
	{ 0x7FFE00D1UL, DEC_BOTH, "neg.\t%r31, %r30",
	  "[PEM32] 8-149 neg: opcd 31, rt 31, ra 30, rb 0, OE 0, xo 104, Rc 1" },
	{ 0x7CA604D0UL, DEC_BOTH, "nego\t%r5, %r6",
	  "[PEM32] 8-149 neg: opcd 31, rt 5, ra 6, rb 0, OE 1, xo 104, Rc 0" },
	{ 0x7CE804D1UL, DEC_BOTH, "nego.\t%r7, %r8",
	  "[PEM32] 8-149 neg: opcd 31, rt 7, ra 8, rb 0, OE 1, xo 104, Rc 1" },
	{ 0x7C642896UL, DEC_BOTH, "mulhw\t%r3, %r4, %r5",
	  "[PEM32] 8-144 mulhw: opcd 31, f1 3, f2 4, f3 5, xo 75, Rc 0" },
	{ 0x7FFEE897UL, DEC_BOTH, "mulhw.\t%r31, %r30, %r29",
	  "[PEM32] 8-144 mulhw: opcd 31, f1 31, f2 30, f3 29, xo 75, Rc 1" },
	{ 0x7C642816UL, DEC_BOTH, "mulhwu\t%r3, %r4, %r5",
	  "[PEM32] 8-145 mulhwu: opcd 31, f1 3, f2 4, f3 5, xo 11, Rc 0" },
	{ 0x7FFEE817UL, DEC_BOTH, "mulhwu.\t%r31, %r30, %r29",
	  "[PEM32] 8-145 mulhwu: opcd 31, f1 31, f2 30, f3 29, xo 11, Rc 1" },
	{ 0x7C642838UL, DEC_BOTH, "and\t%r4, %r3, %r5",
	  "[PEM32] 8-17 and: opcd 31, f1 3, f2 4, f3 5, xo 28, Rc 0" },
	{ 0x7FBEF839UL, DEC_BOTH, "and.\t%r30, %r29, %r31",
	  "[PEM32] 8-17 and: opcd 31, f1 29, f2 30, f3 31, xo 28, Rc 1" },
	{ 0x7C642878UL, DEC_BOTH, "andc\t%r4, %r3, %r5",
	  "[PEM32] 8-18 andc: opcd 31, f1 3, f2 4, f3 5, xo 60, Rc 0" },
	{ 0x7FBEF879UL, DEC_BOTH, "andc.\t%r30, %r29, %r31",
	  "[PEM32] 8-18 andc: opcd 31, f1 29, f2 30, f3 31, xo 60, Rc 1" },
	{ 0x7C642A78UL, DEC_BOTH, "xor\t%r4, %r3, %r5",
	  "[PEM32] 8-204 xor: opcd 31, f1 3, f2 4, f3 5, xo 316, Rc 0" },
	{ 0x7FBEFA79UL, DEC_BOTH, "xor.\t%r30, %r29, %r31",
	  "[PEM32] 8-204 xor: opcd 31, f1 29, f2 30, f3 31, xo 316, Rc 1" },
	{ 0x7C642B38UL, DEC_BOTH, "orc\t%r4, %r3, %r5",
	  "[PEM32] 8-152 orc: opcd 31, f1 3, f2 4, f3 5, xo 412, Rc 0" },
	{ 0x7FBEFB39UL, DEC_BOTH, "orc.\t%r30, %r29, %r31",
	  "[PEM32] 8-152 orc: opcd 31, f1 29, f2 30, f3 31, xo 412, Rc 1" },
	{ 0x7C642BB8UL, DEC_BOTH, "nand\t%r4, %r3, %r5",
	  "[PEM32] 8-148 nand: opcd 31, f1 3, f2 4, f3 5, xo 476, Rc 0" },
	{ 0x7FBEFBB9UL, DEC_BOTH, "nand.\t%r30, %r29, %r31",
	  "[PEM32] 8-148 nand: opcd 31, f1 29, f2 30, f3 31, xo 476, Rc 1" },
	{ 0x7C642A38UL, DEC_BOTH, "eqv\t%r4, %r3, %r5",
	  "[PEM32] 8-54 eqv: opcd 31, f1 3, f2 4, f3 5, xo 284, Rc 0" },
	{ 0x7FBEFA39UL, DEC_BOTH, "eqv.\t%r30, %r29, %r31",
	  "[PEM32] 8-54 eqv: opcd 31, f1 29, f2 30, f3 31, xo 284, Rc 1" },
	{ 0x7C642830UL, DEC_BOTH, "slw\t%r4, %r3, %r5",
	  "[PEM32] 8-160 slw: opcd 31, f1 3, f2 4, f3 5, xo 24, Rc 0" },
	{ 0x7FBEF831UL, DEC_BOTH, "slw.\t%r30, %r29, %r31",
	  "[PEM32] 8-160 slw: opcd 31, f1 29, f2 30, f3 31, xo 24, Rc 1" },
	{ 0x7C642C30UL, DEC_BOTH, "srw\t%r4, %r3, %r5",
	  "[PEM32] 8-163 srw: opcd 31, f1 3, f2 4, f3 5, xo 536, Rc 0" },
	{ 0x7FBEFC31UL, DEC_BOTH, "srw.\t%r30, %r29, %r31",
	  "[PEM32] 8-163 srw: opcd 31, f1 29, f2 30, f3 31, xo 536, Rc 1" },
	{ 0x7C642E30UL, DEC_BOTH, "sraw\t%r4, %r3, %r5",
	  "[PEM32] 8-161 sraw: opcd 31, f1 3, f2 4, f3 5, xo 792, Rc 0" },
	{ 0x7FBEFE31UL, DEC_BOTH, "sraw.\t%r30, %r29, %r31",
	  "[PEM32] 8-161 sraw: opcd 31, f1 29, f2 30, f3 31, xo 792, Rc 1" },
	{ 0x7C642B78UL, DEC_BOTH, "or\t%r4, %r3, %r5",
	  "[PEM32] 8-151 or: opcd 31, f1 3, f2 4, f3 5, xo 444, Rc 0" },
	{ 0x7C641B78UL, DEC_BOTH, "mr\t%r4, %r3",
	  "[PEM32] 8-151 or: opcd 31, f1 3, f2 4, f3 3, xo 444, Rc 0" },
	{ 0x7C641B79UL, DEC_BOTH, "mr.\t%r4, %r3",
	  "[PEM32] 8-151 or: opcd 31, f1 3, f2 4, f3 3, xo 444, Rc 1" },
	{ 0x7FDFF378UL, DEC_BOTH, "mr\t%r31, %r30",
	  "[PEM32] 8-151 or: opcd 31, f1 30, f2 31, f3 30, xo 444, Rc 0" },
	{ 0x7C631B78UL, DEC_BOTH, "mr\t%r3, %r3",
	  "[PEM32] 8-151 or: opcd 31, f1 3, f2 3, f3 3, xo 444, Rc 0" },
	{ 0x7C643379UL, DEC_BOTH, "or.\t%r4, %r3, %r6",
	  "[PEM32] 8-151 or: opcd 31, f1 3, f2 4, f3 6, xo 444, Rc 1" },
	{ 0x7C6428F8UL, DEC_BOTH, "nor\t%r4, %r3, %r5",
	  "[PEM32] 8-150 nor: opcd 31, f1 3, f2 4, f3 5, xo 124, Rc 0" },
	{ 0x7C6418F8UL, DEC_BOTH, "not\t%r4, %r3",
	  "[PEM32] 8-150 nor: opcd 31, f1 3, f2 4, f3 3, xo 124, Rc 0" },
	{ 0x7CE838F9UL, DEC_BOTH, "not.\t%r8, %r7",
	  "[PEM32] 8-150 nor: opcd 31, f1 7, f2 8, f3 7, xo 124, Rc 1" },
	{ 0x7CE848F9UL, DEC_BOTH, "nor.\t%r8, %r7, %r9",
	  "[PEM32] 8-150 nor: opcd 31, f1 7, f2 8, f3 9, xo 124, Rc 1" },
	{ 0x7C640034UL, DEC_BOTH, "cntlzw\t%r4, %r3",
	  "[PEM32] 8-32 cntlzw: opcd 31, f1 3, f2 4, f3 0, xo 26, Rc 0" },
	{ 0x7FFE0035UL, DEC_BOTH, "cntlzw.\t%r30, %r31",
	  "[PEM32] 8-32 cntlzw: opcd 31, f1 31, f2 30, f3 0, xo 26, Rc 1" },
	{ 0x7C640774UL, DEC_BOTH, "extsb\t%r4, %r3",
	  "[PEM32] 8-55 extsb: opcd 31, f1 3, f2 4, f3 0, xo 954, Rc 0" },
	{ 0x7FFE0775UL, DEC_BOTH, "extsb.\t%r30, %r31",
	  "[PEM32] 8-55 extsb: opcd 31, f1 31, f2 30, f3 0, xo 954, Rc 1" },
	{ 0x7C640734UL, DEC_BOTH, "extsh\t%r4, %r3",
	  "[PEM32] 8-56 extsh: opcd 31, f1 3, f2 4, f3 0, xo 922, Rc 0" },
	{ 0x7FFE0735UL, DEC_BOTH, "extsh.\t%r30, %r31",
	  "[PEM32] 8-56 extsh: opcd 31, f1 31, f2 30, f3 0, xo 922, Rc 1" },
	{ 0x7C642E70UL, DEC_BOTH, "srawi\t%r4, %r3, 5",
	  "[PEM32] 8-162 srawi: opcd 31, f1 3, f2 4, f3 5, xo 824, Rc 0" },
	{ 0x7C64FE71UL, DEC_BOTH, "srawi.\t%r4, %r3, 31",
	  "[PEM32] 8-162 srawi: opcd 31, f1 3, f2 4, f3 31, xo 824, Rc 1" },
	{ 0x7C640670UL, DEC_BOTH, "srawi\t%r4, %r3, 0",
	  "[PEM32] 8-162 srawi: opcd 31, f1 3, f2 4, f3 0, xo 824, Rc 0" },
	{ 0x5464103AUL, DEC_BOTH, "slwi\t%r4, %r3, 2",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 2, mb 0, me 29, Rc 0" },
	{ 0x5464083CUL, DEC_BOTH, "slwi\t%r4, %r3, 1",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 1, mb 0, me 30, Rc 0" },
	{ 0x5464F800UL, DEC_BOTH, "slwi\t%r4, %r3, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 31, mb 0, me 0, Rc 0" },
	{ 0x5464003EUL, DEC_BOTH, "rlwinm\t%r4, %r3, 0, 0, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 0, me 31, Rc 0" },
	{ 0x54641038UL, DEC_BOTH, "rlwinm\t%r4, %r3, 2, 0, 28",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 2, mb 0, me 28, Rc 0" },
	{ 0x5464107AUL, DEC_BOTH, "rlwinm\t%r4, %r3, 2, 1, 29",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 2, mb 1, me 29, Rc 0" },
	{ 0x5464F0BEUL, DEC_BOTH, "srwi\t%r4, %r3, 2",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 30, mb 2, me 31, Rc 0" },
	{ 0x5464F87EUL, DEC_BOTH, "srwi\t%r4, %r3, 1",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 31, mb 1, me 31, Rc 0" },
	{ 0x54640FFEUL, DEC_BOTH, "srwi\t%r4, %r3, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 1, mb 31, me 31, Rc 0" },
	{ 0x5464843EUL, DEC_BOTH, "srwi\t%r4, %r3, 16",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 16, mb 16, me 31, Rc 0" },
	{ 0x5464F0FEUL, DEC_BOTH, "rlwinm\t%r4, %r3, 30, 3, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 30, mb 3, me 31, Rc 0" },
	{ 0x5464007EUL, DEC_BOTH, "clrlwi\t%r4, %r3, 1",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 1, me 31, Rc 0" },
	{ 0x5464063EUL, DEC_BOTH, "clrlwi\t%r4, %r3, 24",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 24, me 31, Rc 0" },
	{ 0x546407FEUL, DEC_BOTH, "clrlwi\t%r4, %r3, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 31, me 31, Rc 0" },
	{ 0x5464043EUL, DEC_BOTH, "clrlwi\t%r4, %r3, 16",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 16, me 31, Rc 0" },
	{ 0x5464003CUL, DEC_BOTH, "clrrwi\t%r4, %r3, 1",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 0, me 30, Rc 0" },
	{ 0x5464003AUL, DEC_BOTH, "clrrwi\t%r4, %r3, 2",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 0, me 29, Rc 0" },
	{ 0x54640000UL, DEC_BOTH, "clrrwi\t%r4, %r3, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 0, me 0, Rc 0" },
	{ 0x54640036UL, DEC_BOTH, "clrrwi\t%r4, %r3, 4",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 0, me 27, Rc 0" },
	{ 0x5464083EUL, DEC_BOTH, "rotlwi\t%r4, %r3, 1",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 1, mb 0, me 31, Rc 0" },
	{ 0x5464F83EUL, DEC_BOTH, "rotlwi\t%r4, %r3, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 31, mb 0, me 31, Rc 0" },
	{ 0x5464403EUL, DEC_BOTH, "rotlwi\t%r4, %r3, 8",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 8, mb 0, me 31, Rc 0" },
	{ 0x54640154UL, DEC_BOTH, "rlwinm\t%r4, %r3, 0, 5, 10",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 5, me 10, Rc 0" },
	{ 0x54642327UL, DEC_BOTH, "rlwinm.\t%r4, %r3, 4, 12, 19",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 4, mb 12, me 19, Rc 1" },
	{ 0x5464103BUL, DEC_BOTH, "slwi.\t%r4, %r3, 2",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 2, mb 0, me 29, Rc 1" },
	{ 0x5464F0BFUL, DEC_BOTH, "srwi.\t%r4, %r3, 2",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 30, mb 2, me 31, Rc 1" },
	{ 0x5464063FUL, DEC_BOTH, "clrlwi.\t%r4, %r3, 24",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 24, me 31, Rc 1" },
	{ 0x57FE69F2UL, DEC_BOTH, "rlwinm\t%r30, %r31, 13, 7, 25",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 31, ra 30, sh/rb 13, mb 7, me 25, Rc 0" },
	{ 0x5064442EUL, DEC_BOTH, "rlwimi\t%r4, %r3, 8, 16, 23",
	  "[PEM32] 8-156 rlwimi: opcd 20, rs 3, ra 4, sh/rb 8, mb 16, me 23, Rc 0" },
	{ 0x5064003FUL, DEC_BOTH, "rlwimi.\t%r4, %r3, 0, 0, 31",
	  "[PEM32] 8-156 rlwimi: opcd 20, rs 3, ra 4, sh/rb 0, mb 0, me 31, Rc 1" },
	{ 0x5C64283EUL, DEC_BOTH, "rlwnm\t%r4, %r3, %r5, 0, 31",
	  "[PEM32] 8-158 rlwnm: opcd 23, rs 3, ra 4, sh/rb 5, mb 0, me 31, Rc 0" },
	{ 0x5C6429D9UL, DEC_BOTH, "rlwnm.\t%r4, %r3, %r5, 7, 12",
	  "[PEM32] 8-158 rlwnm: opcd 23, rs 3, ra 4, sh/rb 5, mb 7, me 12, Rc 1" },
	{ 0x4800000CUL, DEC_BOTH, "b\t.+12",
	  "[PEM32] 8-21 bx: opcd 18, LI 12 (0xC), AA 0, LK 0" },
	{ 0x4BFFFFF8UL, DEC_BOTH, "b\t.-8",
	  "[PEM32] 8-21 bx: opcd 18, LI -8 (0x3FFFFF8), AA 0, LK 0" },
	{ 0x48000000UL, DEC_BOTH, "b\t.+0",
	  "[PEM32] 8-21 bx: opcd 18, LI 0 (0x0), AA 0, LK 0" },
	{ 0x49FFFFFCUL, DEC_BOTH, "b\t.+33554428",
	  "[PEM32] 8-21 bx: opcd 18, LI 33554428 (0x1FFFFFC), AA 0, LK 0" },
	{ 0x4A000000UL, DEC_BOTH, "b\t.-33554432",
	  "[PEM32] 8-21 bx: opcd 18, LI -33554432 (0x2000000), AA 0, LK 0" },
	{ 0x48000005UL, DEC_BOTH, "bl\t.+4",
	  "[PEM32] 8-21 bx: opcd 18, LI 4 (0x4), AA 0, LK 1" },
	{ 0x4BFFFF01UL, DEC_BOTH, "bl\t.-256",
	  "[PEM32] 8-21 bx: opcd 18, LI -256 (0x3FFFF00), AA 0, LK 1" },
	{ 0x48000102UL, DEC_BOTH, "ba\t256",
	  "[PEM32] 8-21 bx: opcd 18, LI 256 (0x100), AA 1, LK 0" },
	{ 0x4BFFFFFEUL, DEC_BOTH, "ba\t-4",
	  "[PEM32] 8-21 bx: opcd 18, LI -4 (0x3FFFFFC), AA 1, LK 0" },
	{ 0x48002003UL, DEC_BOTH, "bla\t8192",
	  "[PEM32] 8-21 bx: opcd 18, LI 8192 (0x2000), AA 1, LK 1" },
	{ 0x4BFFE003UL, DEC_BOTH, "bla\t-8192",
	  "[PEM32] 8-21 bx: opcd 18, LI -8192 (0x3FFE000), AA 1, LK 1" },
	{ 0x41800008UL, DEC_BOTH, "blt\t.+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 0, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4080FFF8UL, DEC_BOTH, "bge\t.-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 0, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x41810008UL, DEC_BOTH, "bgt\t.+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 1, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4081FFF8UL, DEC_BOTH, "ble\t.-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 1, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x41820008UL, DEC_BOTH, "beq\t.+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 2, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4082FFF8UL, DEC_BOTH, "bne\t.-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 2, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x41830008UL, DEC_BOTH, "bun\t.+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 3, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4083FFF8UL, DEC_BOTH, "bnu\t.-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 3, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x41840008UL, DEC_BOTH, "blt\t%cr1, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 4, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4084FFF8UL, DEC_BOTH, "bge\t%cr1, .-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 4, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x41850008UL, DEC_BOTH, "bgt\t%cr1, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 5, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4085FFF8UL, DEC_BOTH, "ble\t%cr1, .-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 5, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x41860008UL, DEC_BOTH, "beq\t%cr1, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 6, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4086FFF8UL, DEC_BOTH, "bne\t%cr1, .-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 6, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x41870008UL, DEC_BOTH, "bun\t%cr1, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 7, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4087FFF8UL, DEC_BOTH, "bnu\t%cr1, .-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 7, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x41940008UL, DEC_BOTH, "blt\t%cr5, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 20, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4094FFF8UL, DEC_BOTH, "bge\t%cr5, .-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 20, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x41950008UL, DEC_BOTH, "bgt\t%cr5, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 21, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4095FFF8UL, DEC_BOTH, "ble\t%cr5, .-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 21, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x41960008UL, DEC_BOTH, "beq\t%cr5, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 22, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4096FFF8UL, DEC_BOTH, "bne\t%cr5, .-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 22, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x41970008UL, DEC_BOTH, "bun\t%cr5, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 23, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4097FFF8UL, DEC_BOTH, "bnu\t%cr5, .-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 23, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x419C0008UL, DEC_BOTH, "blt\t%cr7, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 28, BD 8 (0x8), AA 0, LK 0" },
	{ 0x409CFFF8UL, DEC_BOTH, "bge\t%cr7, .-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 28, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x419D0008UL, DEC_BOTH, "bgt\t%cr7, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 29, BD 8 (0x8), AA 0, LK 0" },
	{ 0x409DFFF8UL, DEC_BOTH, "ble\t%cr7, .-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 29, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x419E0008UL, DEC_BOTH, "beq\t%cr7, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 30, BD 8 (0x8), AA 0, LK 0" },
	{ 0x409EFFF8UL, DEC_BOTH, "bne\t%cr7, .-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 30, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x419F0008UL, DEC_BOTH, "bun\t%cr7, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 31, BD 8 (0x8), AA 0, LK 0" },
	{ 0x409FFFF8UL, DEC_BOTH, "bnu\t%cr7, .-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 31, BD -8 (0xFFF8), AA 0, LK 0" },
	{ 0x41827FFCUL, DEC_BOTH, "beq\t.+32764",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 2, BD 32764 (0x7FFC), AA 0, LK 0" },
	{ 0x40828000UL, DEC_BOTH, "bne\t.-32768",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 2, BD -32768 (0x8000), AA 0, LK 0" },
	{ 0x42800008UL, DEC_BOTH, "bc\t20, 0, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 20, BI 0, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4200FFF0UL, DEC_BOTH, "bc\t16, 0, .-16",
	  "[PEM32] 8-22 bcx: opcd 16, BO 16, BI 0, BD -16 (0xFFF0), AA 0, LK 0" },
	{ 0x42400010UL, DEC_BOTH, "bc\t18, 0, .+16",
	  "[PEM32] 8-22 bcx: opcd 16, BO 18, BI 0, BD 16 (0x10), AA 0, LK 0" },
	{ 0x41020008UL, DEC_BOTH, "bc\t8, 2, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 8, BI 2, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4145FFFCUL, DEC_BOTH, "bc\t10, 5, .-4",
	  "[PEM32] 8-22 bcx: opcd 16, BO 10, BI 5, BD -4 (0xFFFC), AA 0, LK 0" },
	{ 0x4006000CUL, DEC_BOTH, "bc\t0, 6, .+12",
	  "[PEM32] 8-22 bcx: opcd 16, BO 0, BI 6, BD 12 (0xC), AA 0, LK 0" },
	{ 0x405F000CUL, DEC_BOTH, "bc\t2, 31, .+12",
	  "[PEM32] 8-22 bcx: opcd 16, BO 2, BI 31, BD 12 (0xC), AA 0, LK 0" },
	{ 0x41A20008UL, DEC_BOTH, "bc\t13, 2, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 13, BI 2, BD 8 (0x8), AA 0, LK 0" },
	{ 0x40A20008UL, DEC_BOTH, "bc\t5, 2, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 5, BI 2, BD 8 (0x8), AA 0, LK 0" },
	{ 0x41C20008UL, DEC_BOTH, "bc\t14, 2, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 14, BI 2, BD 8 (0x8), AA 0, LK 0" },
	{ 0x41E20008UL, DEC_BOTH, "bc\t15, 2, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 15, BI 2, BD 8 (0x8), AA 0, LK 0" },
	{ 0x41820009UL, DEC_BOTH, "bcl\t12, 2, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 2, BD 8 (0x8), AA 0, LK 1" },
	{ 0x4082FFF9UL, DEC_BOTH, "bcl\t4, 2, .-8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 2, BD -8 (0xFFF8), AA 0, LK 1" },
	{ 0x429F0005UL, DEC_BOTH, "bcl\t20, 31, .+4",
	  "[PEM32] 8-22 bcx: opcd 16, BO 20, BI 31, BD 4 (0x4), AA 0, LK 1" },
	{ 0x41820012UL, DEC_BOTH, "bca\t12, 2, 16",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 2, BD 16 (0x10), AA 1, LK 0" },
	{ 0x4086FFF2UL, DEC_BOTH, "bca\t4, 6, -16",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 6, BD -16 (0xFFF0), AA 1, LK 0" },
	{ 0x41820013UL, DEC_BOTH, "bcla\t12, 2, 16",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 2, BD 16 (0x10), AA 1, LK 1" },
	{ 0x4200FFFBUL, DEC_BOTH, "bcla\t16, 0, -8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 16, BI 0, BD -8 (0xFFF8), AA 1, LK 1" },
	{ 0x4E800020UL, DEC_BOTH, "blr",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 20, BI/crbA 0, xo 16, LK 0" },
	{ 0x4E800021UL, DEC_BOTH, "bclrl\t20, 0",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 20, BI/crbA 0, xo 16, LK 1" },
	{ 0x4E810020UL, DEC_BOTH, "bclr\t20, 1",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 20, BI/crbA 1, xo 16, LK 0" },
	{ 0x4E9F0020UL, DEC_BOTH, "bclr\t20, 31",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 20, BI/crbA 31, xo 16, LK 0" },
	{ 0x4D800020UL, DEC_BOTH, "bltlr",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 12, BI/crbA 0, xo 16, LK 0" },
	{ 0x4C800020UL, DEC_BOTH, "bgelr",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 4, BI/crbA 0, xo 16, LK 0" },
	{ 0x4D810020UL, DEC_BOTH, "bgtlr",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 12, BI/crbA 1, xo 16, LK 0" },
	{ 0x4C810020UL, DEC_BOTH, "blelr",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 4, BI/crbA 1, xo 16, LK 0" },
	{ 0x4D820020UL, DEC_BOTH, "beqlr",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 12, BI/crbA 2, xo 16, LK 0" },
	{ 0x4C820020UL, DEC_BOTH, "bnelr",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 4, BI/crbA 2, xo 16, LK 0" },
	{ 0x4D830020UL, DEC_BOTH, "bunlr",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 12, BI/crbA 3, xo 16, LK 0" },
	{ 0x4C830020UL, DEC_BOTH, "bnulr",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 4, BI/crbA 3, xo 16, LK 0" },
	{ 0x4D860020UL, DEC_BOTH, "beqlr\t%cr1",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 12, BI/crbA 6, xo 16, LK 0" },
	{ 0x4C9E0020UL, DEC_BOTH, "bnelr\t%cr7",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 4, BI/crbA 30, xo 16, LK 0" },
	{ 0x4D8C0020UL, DEC_BOTH, "bltlr\t%cr3",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 12, BI/crbA 12, xo 16, LK 0" },
	{ 0x4C8B0020UL, DEC_BOTH, "bnulr\t%cr2",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 4, BI/crbA 11, xo 16, LK 0" },
	{ 0x4D820021UL, DEC_BOTH, "bclrl\t12, 2",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 12, BI/crbA 2, xo 16, LK 1" },
	{ 0x4E000020UL, DEC_BOTH, "bclr\t16, 0",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 16, BI/crbA 0, xo 16, LK 0" },
	{ 0x4DA20020UL, DEC_BOTH, "bclr\t13, 2",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 13, BI/crbA 2, xo 16, LK 0" },
	{ 0x4CA20020UL, DEC_BOTH, "bclr\t5, 2",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 5, BI/crbA 2, xo 16, LK 0" },
	{ 0x4E800420UL, DEC_BOTH, "bctr",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 20, BI/crbA 0, xo 528, LK 0" },
	{ 0x4E800421UL, DEC_BOTH, "bctrl",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 20, BI/crbA 0, xo 528, LK 1" },
	{ 0x4E830420UL, DEC_BOTH, "bcctr\t20, 3",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 20, BI/crbA 3, xo 528, LK 0" },
	{ 0x4E830421UL, DEC_BOTH, "bcctrl\t20, 3",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 20, BI/crbA 3, xo 528, LK 1" },
	{ 0x4D800420UL, DEC_BOTH, "bcctr\t12, 0",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 12, BI/crbA 0, xo 528, LK 0" },
	{ 0x4C800420UL, DEC_BOTH, "bcctr\t4, 0",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 4, BI/crbA 0, xo 528, LK 0" },
	{ 0x4D810420UL, DEC_BOTH, "bcctr\t12, 1",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 12, BI/crbA 1, xo 528, LK 0" },
	{ 0x4C810420UL, DEC_BOTH, "bcctr\t4, 1",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 4, BI/crbA 1, xo 528, LK 0" },
	{ 0x4D820420UL, DEC_BOTH, "bcctr\t12, 2",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 12, BI/crbA 2, xo 528, LK 0" },
	{ 0x4C820420UL, DEC_BOTH, "bcctr\t4, 2",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 4, BI/crbA 2, xo 528, LK 0" },
	{ 0x4D830420UL, DEC_BOTH, "bcctr\t12, 3",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 12, BI/crbA 3, xo 528, LK 0" },
	{ 0x4C830420UL, DEC_BOTH, "bcctr\t4, 3",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 4, BI/crbA 3, xo 528, LK 0" },
	{ 0x4D990420UL, DEC_BOTH, "bcctr\t12, 25",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 12, BI/crbA 25, xo 528, LK 0" },
	{ 0x4C940420UL, DEC_BOTH, "bcctr\t4, 20",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 4, BI/crbA 20, xo 528, LK 0" },
	{ 0x4D820421UL, DEC_BOTH, "bcctrl\t12, 2",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 12, BI/crbA 2, xo 528, LK 1" },
	{ 0x4DA20420UL, DEC_BOTH, "bcctr\t13, 2",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 13, BI/crbA 2, xo 528, LK 0" },
	{ 0x44000002UL, DEC_BOTH, "sc",
	  "[PEM32] 8-159 sc: opcd 17, bit 30 = 1" },
	{ 0x4C853202UL, DEC_BOTH, "crand\t4, 5, 6",
	  "[PEM32] 8-33 crand: opcd 19, crbD 4, crbA 5, crbB 6, xo 257" },
	{ 0x4FE07A02UL, DEC_BOTH, "crand\t31, 0, 15",
	  "[PEM32] 8-33 crand: opcd 19, crbD 31, crbA 0, crbB 15, xo 257" },
	{ 0x4C853382UL, DEC_BOTH, "cror\t4, 5, 6",
	  "[PEM32] 8-38 cror: opcd 19, crbD 4, crbA 5, crbB 6, xo 449" },
	{ 0x4FE07B82UL, DEC_BOTH, "cror\t31, 0, 15",
	  "[PEM32] 8-38 cror: opcd 19, crbD 31, crbA 0, crbB 15, xo 449" },
	{ 0x4C853182UL, DEC_BOTH, "crxor\t4, 5, 6",
	  "[PEM32] 8-40 crxor: opcd 19, crbD 4, crbA 5, crbB 6, xo 193" },
	{ 0x4FE07982UL, DEC_BOTH, "crxor\t31, 0, 15",
	  "[PEM32] 8-40 crxor: opcd 19, crbD 31, crbA 0, crbB 15, xo 193" },
	{ 0x4C8531C2UL, DEC_BOTH, "crnand\t4, 5, 6",
	  "[PEM32] 8-36 crnand: opcd 19, crbD 4, crbA 5, crbB 6, xo 225" },
	{ 0x4FE079C2UL, DEC_BOTH, "crnand\t31, 0, 15",
	  "[PEM32] 8-36 crnand: opcd 19, crbD 31, crbA 0, crbB 15, xo 225" },
	{ 0x4C853042UL, DEC_BOTH, "crnor\t4, 5, 6",
	  "[PEM32] 8-37 crnor: opcd 19, crbD 4, crbA 5, crbB 6, xo 33" },
	{ 0x4FE07842UL, DEC_BOTH, "crnor\t31, 0, 15",
	  "[PEM32] 8-37 crnor: opcd 19, crbD 31, crbA 0, crbB 15, xo 33" },
	{ 0x4C853242UL, DEC_BOTH, "creqv\t4, 5, 6",
	  "[PEM32] 8-35 creqv: opcd 19, crbD 4, crbA 5, crbB 6, xo 289" },
	{ 0x4FE07A42UL, DEC_BOTH, "creqv\t31, 0, 15",
	  "[PEM32] 8-35 creqv: opcd 19, crbD 31, crbA 0, crbB 15, xo 289" },
	{ 0x4C853102UL, DEC_BOTH, "crandc\t4, 5, 6",
	  "[PEM32] 8-34 crandc: opcd 19, crbD 4, crbA 5, crbB 6, xo 129" },
	{ 0x4FE07902UL, DEC_BOTH, "crandc\t31, 0, 15",
	  "[PEM32] 8-34 crandc: opcd 19, crbD 31, crbA 0, crbB 15, xo 129" },
	{ 0x4C853342UL, DEC_BOTH, "crorc\t4, 5, 6",
	  "[PEM32] 8-39 crorc: opcd 19, crbD 4, crbA 5, crbB 6, xo 417" },
	{ 0x4FE07B42UL, DEC_BOTH, "crorc\t31, 0, 15",
	  "[PEM32] 8-39 crorc: opcd 19, crbD 31, crbA 0, crbB 15, xo 417" },
	{ 0x4CC63242UL, DEC_BOTH, "crset\t6",
	  "[PEM32] 8-35 creqv: opcd 19, crbD 6, crbA 6, crbB 6, xo 289" },
	{ 0x4C000242UL, DEC_BOTH, "crset\t0",
	  "[PEM32] 8-35 creqv: opcd 19, crbD 0, crbA 0, crbB 0, xo 289" },
	{ 0x4FFFFA42UL, DEC_BOTH, "crset\t31",
	  "[PEM32] 8-35 creqv: opcd 19, crbD 31, crbA 31, crbB 31, xo 289" },
	{ 0x4CC63182UL, DEC_BOTH, "crclr\t6",
	  "[PEM32] 8-40 crxor: opcd 19, crbD 6, crbA 6, crbB 6, xo 193" },
	{ 0x4FFFF982UL, DEC_BOTH, "crclr\t31",
	  "[PEM32] 8-40 crxor: opcd 19, crbD 31, crbA 31, crbB 31, xo 193" },
	{ 0x4C000982UL, DEC_BOTH, "crxor\t0, 0, 1",
	  "[PEM32] 8-40 crxor: opcd 19, crbD 0, crbA 0, crbB 1, xo 193" },
	{ 0x4C221242UL, DEC_BOTH, "creqv\t1, 2, 2",
	  "[PEM32] 8-35 creqv: opcd 19, crbD 1, crbA 2, crbB 2, xo 289" },
	{ 0x4CC63382UL, DEC_BOTH, "cror\t6, 6, 6",
	  "[PEM32] 8-38 cror: opcd 19, crbD 6, crbA 6, crbB 6, xo 449" },
	{ 0x4D140000UL, DEC_BOTH, "mcrf\t%cr2, %cr5",
	  "[PEM32] 8-121 mcrf: opcd 19, crfD 2, crfS 5, xo 0" },
	{ 0x4F800000UL, DEC_BOTH, "mcrf\t%cr7, %cr0",
	  "[PEM32] 8-121 mcrf: opcd 19, crfD 7, crfS 0, xo 0" },
	{ 0x7D800400UL, DEC_BOTH, "mcrxr\t%cr3",
	  "[PEM32] 8-123 mcrxr: opcd 31, crfD 3, xo 512" },
	{ 0x7C600026UL, DEC_BOTH, "mfcr\t%r3",
	  "[PEM32] 8-124 mfcr: opcd 31, f1 3, f2 0, f3 0, xo 19, Rc 0" },
	{ 0x7FE00026UL, DEC_BOTH, "mfcr\t%r31",
	  "[PEM32] 8-124 mfcr: opcd 31, f1 31, f2 0, f3 0, xo 19, Rc 0" },
	{ 0x7C6FF120UL, DEC_BOTH, "mtcrf\t255, %r3",
	  "[PEM32] 8-133 mtcrf: opcd 31, rs 3, CRM 0xFF, xo 144" },
	{ 0x7D801120UL, DEC_BOTH, "mtcrf\t1, %r12",
	  "[PEM32] 8-133 mtcrf: opcd 31, rs 12, CRM 0x01, xo 144" },
	{ 0x7CA80120UL, DEC_BOTH, "mtcrf\t128, %r5",
	  "[PEM32] 8-133 mtcrf: opcd 31, rs 5, CRM 0x80, xo 144" },
	{ 0x7C0802A6UL, DEC_BOTH, "mflr\t%r0",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 0, spr/tbr 8 (field halves swapped: 8||0 = 0x100), xo 339" },
	{ 0x7FE802A6UL, DEC_BOTH, "mflr\t%r31",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 31, spr/tbr 8 (field halves swapped: 8||0 = 0x100), xo 339" },
	{ 0x7C6902A6UL, DEC_BOTH, "mfctr\t%r3",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 3, spr/tbr 9 (field halves swapped: 9||0 = 0x120), xo 339" },
	{ 0x7C8102A6UL, DEC_BOTH, "mfxer\t%r4",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 4, spr/tbr 1 (field halves swapped: 1||0 = 0x20), xo 339" },
	{ 0x7CA042A6UL, DEC_BOTH, "mfspr\t%r5, 256",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 5, spr/tbr 256 (field halves swapped: 0||8 = 0x8), xo 339" },
	{ 0x7CDF42A6UL, DEC_BOTH, "mfspr\t%r6, 287",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 6, spr/tbr 287 (field halves swapped: 31||8 = 0x3E8), xo 339" },
	{ 0x7CE002A6UL, DEC_BOTH, "mfspr\t%r7, 0",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 7, spr/tbr 0 (field halves swapped: 0||0 = 0x0), xo 339" },
	{ 0x7D1FFAA6UL, DEC_BOTH, "mfspr\t%r8, 1023",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 8, spr/tbr 1023 (field halves swapped: 31||31 = 0x3FF), xo 339" },
	{ 0x7D200AA6UL, DEC_BOTH, "mfspr\t%r9, 32",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 9, spr/tbr 32 (field halves swapped: 0||1 = 0x1), xo 339" },
	{ 0x7D5F02A6UL, DEC_BOTH, "mfspr\t%r10, 31",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 10, spr/tbr 31 (field halves swapped: 31||0 = 0x3E0), xo 339" },
	{ 0x7C0803A6UL, DEC_BOTH, "mtlr\t%r0",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 0, spr/tbr 8 (field halves swapped: 8||0 = 0x100), xo 467" },
	{ 0x7D8803A6UL, DEC_BOTH, "mtlr\t%r12",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 12, spr/tbr 8 (field halves swapped: 8||0 = 0x100), xo 467" },
	{ 0x7C6903A6UL, DEC_BOTH, "mtctr\t%r3",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 3, spr/tbr 9 (field halves swapped: 9||0 = 0x120), xo 467" },
	{ 0x7C8103A6UL, DEC_BOTH, "mtxer\t%r4",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 4, spr/tbr 1 (field halves swapped: 1||0 = 0x20), xo 467" },
	{ 0x7CA043A6UL, DEC_BOTH, "mtspr\t256, %r5",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 5, spr/tbr 256 (field halves swapped: 0||8 = 0x8), xo 467" },
	{ 0x7CD043A6UL, DEC_BOTH, "mtspr\t272, %r6",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 6, spr/tbr 272 (field halves swapped: 16||8 = 0x208), xo 467" },
	{ 0x7CEA03A6UL, DEC_BOTH, "mtspr\t10, %r7",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 7, spr/tbr 10 (field halves swapped: 10||0 = 0x140), xo 467" },
	{ 0x7D080BA6UL, DEC_BOTH, "mtspr\t40, %r8",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 8, spr/tbr 40 (field halves swapped: 8||1 = 0x101), xo 467" },
	{ 0x7C6C42E6UL, DEC_BOTH, "mftb\t%r3, 268",
	  "[PEM32] 8-132 mftb: opcd 31, rt/rs 3, spr/tbr 268 (field halves swapped: 12||8 = 0x188), xo 371" },
	{ 0x7C8D42E6UL, DEC_BOTH, "mftb\t%r4, 269",
	  "[PEM32] 8-132 mftb: opcd 31, rt/rs 4, spr/tbr 269 (field halves swapped: 13||8 = 0x1A8), xo 371" },
	{ 0x4C00012CUL, DEC_BOTH, "isync",
	  "[PEM32] 8-90 isync: opcd 19, xo 150" },
	{ 0x7C0006ACUL, DEC_BOTH, "eieio",
	  "[PEM32] 8-52 eieio: opcd 31, xo 854" },
	{ 0x7C0004ACUL, DEC_BOTH, "sync",
	  "[PEM32] 8-198 sync: opcd 31, L 0, xo 598" },
	{ 0x7C0320ACUL, DEC_BOTH, "dcbf\t%r3, %r4",
	  "[PEM32] 8-42 dcbf: opcd 31, f1 0, f2 3, f3 4, xo 86, Rc 0" },
	{ 0x7C00F8ACUL, DEC_BOTH, "dcbf\t%r0, %r31",
	  "[PEM32] 8-42 dcbf: opcd 31, f1 0, f2 0, f3 31, xo 86, Rc 0" },
	{ 0x7C03206CUL, DEC_BOTH, "dcbst\t%r3, %r4",
	  "[PEM32] 8-44 dcbst: opcd 31, f1 0, f2 3, f3 4, xo 54, Rc 0" },
	{ 0x7C00F86CUL, DEC_BOTH, "dcbst\t%r0, %r31",
	  "[PEM32] 8-44 dcbst: opcd 31, f1 0, f2 0, f3 31, xo 54, Rc 0" },
	{ 0x7C03222CUL, DEC_BOTH, "dcbt\t%r3, %r4",
	  "[PEM32] 8-45 dcbt: opcd 31, f1 0, f2 3, f3 4, xo 278, Rc 0" },
	{ 0x7C00FA2CUL, DEC_BOTH, "dcbt\t%r0, %r31",
	  "[PEM32] 8-45 dcbt: opcd 31, f1 0, f2 0, f3 31, xo 278, Rc 0" },
	{ 0x7C0321ECUL, DEC_BOTH, "dcbtst\t%r3, %r4",
	  "[PEM32] 8-46 dcbtst: opcd 31, f1 0, f2 3, f3 4, xo 246, Rc 0" },
	{ 0x7C00F9ECUL, DEC_BOTH, "dcbtst\t%r0, %r31",
	  "[PEM32] 8-46 dcbtst: opcd 31, f1 0, f2 0, f3 31, xo 246, Rc 0" },
	{ 0x7C0327ECUL, DEC_BOTH, "dcbz\t%r3, %r4",
	  "[PEM32] 8-47 dcbz: opcd 31, f1 0, f2 3, f3 4, xo 1014, Rc 0" },
	{ 0x7C00FFECUL, DEC_BOTH, "dcbz\t%r0, %r31",
	  "[PEM32] 8-47 dcbz: opcd 31, f1 0, f2 0, f3 31, xo 1014, Rc 0" },
	{ 0x7C0327ACUL, DEC_BOTH, "icbi\t%r3, %r4",
	  "[PEM32] 8-89 icbi: opcd 31, f1 0, f2 3, f3 4, xo 982, Rc 0" },
	{ 0x7C00FFACUL, DEC_BOTH, "icbi\t%r0, %r31",
	  "[PEM32] 8-89 icbi: opcd 31, f1 0, f2 0, f3 31, xo 982, Rc 0" },
	{ 0xFC22182AUL, DEC_BOTH, "fadd\t%f1, %f2, %f3",
	  "[PEM32] 8-58 fadd: opcd 63, frt 1, fra 2, frb 3, frc 0, xo 21, Rc 0" },
	{ 0xFFFEE82BUL, DEC_BOTH, "fadd.\t%f31, %f30, %f29",
	  "[PEM32] 8-58 fadd: opcd 63, frt 31, fra 30, frb 29, frc 0, xo 21, Rc 1" },
	{ 0xFC221828UL, DEC_BOTH, "fsub\t%f1, %f2, %f3",
	  "[PEM32] 8-87 fsub: opcd 63, frt 1, fra 2, frb 3, frc 0, xo 20, Rc 0" },
	{ 0xFFFEE829UL, DEC_BOTH, "fsub.\t%f31, %f30, %f29",
	  "[PEM32] 8-87 fsub: opcd 63, frt 31, fra 30, frb 29, frc 0, xo 20, Rc 1" },
	{ 0xFC221824UL, DEC_BOTH, "fdiv\t%f1, %f2, %f3",
	  "[PEM32] 8-64 fdiv: opcd 63, frt 1, fra 2, frb 3, frc 0, xo 18, Rc 0" },
	{ 0xFFFEE825UL, DEC_BOTH, "fdiv.\t%f31, %f30, %f29",
	  "[PEM32] 8-64 fdiv: opcd 63, frt 31, fra 30, frb 29, frc 0, xo 18, Rc 1" },
	{ 0xEC22182AUL, DEC_BOTH, "fadds\t%f1, %f2, %f3",
	  "[PEM32] 8-59 fadds: opcd 59, frt 1, fra 2, frb 3, frc 0, xo 21, Rc 0" },
	{ 0xEFFEE82BUL, DEC_BOTH, "fadds.\t%f31, %f30, %f29",
	  "[PEM32] 8-59 fadds: opcd 59, frt 31, fra 30, frb 29, frc 0, xo 21, Rc 1" },
	{ 0xEC221828UL, DEC_BOTH, "fsubs\t%f1, %f2, %f3",
	  "[PEM32] 8-88 fsubs: opcd 59, frt 1, fra 2, frb 3, frc 0, xo 20, Rc 0" },
	{ 0xEFFEE829UL, DEC_BOTH, "fsubs.\t%f31, %f30, %f29",
	  "[PEM32] 8-88 fsubs: opcd 59, frt 31, fra 30, frb 29, frc 0, xo 20, Rc 1" },
	{ 0xEC221824UL, DEC_BOTH, "fdivs\t%f1, %f2, %f3",
	  "[PEM32] 8-65 fdivs: opcd 59, frt 1, fra 2, frb 3, frc 0, xo 18, Rc 0" },
	{ 0xEFFEE825UL, DEC_BOTH, "fdivs.\t%f31, %f30, %f29",
	  "[PEM32] 8-65 fdivs: opcd 59, frt 31, fra 30, frb 29, frc 0, xo 18, Rc 1" },
	{ 0xFC2200F2UL, DEC_BOTH, "fmul\t%f1, %f2, %f3",
	  "[PEM32] 8-71 fmul: opcd 63, frt 1, fra 2, frb 0, frc 3, xo 25, Rc 0" },
	{ 0xFFFE0773UL, DEC_BOTH, "fmul.\t%f31, %f30, %f29",
	  "[PEM32] 8-71 fmul: opcd 63, frt 31, fra 30, frb 0, frc 29, xo 25, Rc 1" },
	{ 0xEC2200F2UL, DEC_BOTH, "fmuls\t%f1, %f2, %f3",
	  "[PEM32] 8-72 fmuls: opcd 59, frt 1, fra 2, frb 0, frc 3, xo 25, Rc 0" },
	{ 0xEFFE0773UL, DEC_BOTH, "fmuls.\t%f31, %f30, %f29",
	  "[PEM32] 8-72 fmuls: opcd 59, frt 31, fra 30, frb 0, frc 29, xo 25, Rc 1" },
	{ 0xFC22193AUL, DEC_BOTH, "fmadd\t%f1, %f2, %f4, %f3",
	  "[PEM32] 8-66 fmadd: opcd 63, frt 1, fra 2, frb 3, frc 4, xo 29, Rc 0" },
	{ 0xFFFEEF3BUL, DEC_BOTH, "fmadd.\t%f31, %f30, %f28, %f29",
	  "[PEM32] 8-66 fmadd: opcd 63, frt 31, fra 30, frb 29, frc 28, xo 29, Rc 1" },
	{ 0xFC221938UL, DEC_BOTH, "fmsub\t%f1, %f2, %f4, %f3",
	  "[PEM32] 8-69 fmsub: opcd 63, frt 1, fra 2, frb 3, frc 4, xo 28, Rc 0" },
	{ 0xFFFEEF39UL, DEC_BOTH, "fmsub.\t%f31, %f30, %f28, %f29",
	  "[PEM32] 8-69 fmsub: opcd 63, frt 31, fra 30, frb 29, frc 28, xo 28, Rc 1" },
	{ 0xFC22193EUL, DEC_BOTH, "fnmadd\t%f1, %f2, %f4, %f3",
	  "[PEM32] 8-75 fnmadd: opcd 63, frt 1, fra 2, frb 3, frc 4, xo 31, Rc 0" },
	{ 0xFFFEEF3FUL, DEC_BOTH, "fnmadd.\t%f31, %f30, %f28, %f29",
	  "[PEM32] 8-75 fnmadd: opcd 63, frt 31, fra 30, frb 29, frc 28, xo 31, Rc 1" },
	{ 0xFC22193CUL, DEC_BOTH, "fnmsub\t%f1, %f2, %f4, %f3",
	  "[PEM32] 8-77 fnmsub: opcd 63, frt 1, fra 2, frb 3, frc 4, xo 30, Rc 0" },
	{ 0xFFFEEF3DUL, DEC_BOTH, "fnmsub.\t%f31, %f30, %f28, %f29",
	  "[PEM32] 8-77 fnmsub: opcd 63, frt 31, fra 30, frb 29, frc 28, xo 30, Rc 1" },
	{ 0xEC22193AUL, DEC_BOTH, "fmadds\t%f1, %f2, %f4, %f3",
	  "[PEM32] 8-67 fmadds: opcd 59, frt 1, fra 2, frb 3, frc 4, xo 29, Rc 0" },
	{ 0xEFFEEF3BUL, DEC_BOTH, "fmadds.\t%f31, %f30, %f28, %f29",
	  "[PEM32] 8-67 fmadds: opcd 59, frt 31, fra 30, frb 29, frc 28, xo 29, Rc 1" },
	{ 0xEC221938UL, DEC_BOTH, "fmsubs\t%f1, %f2, %f4, %f3",
	  "[PEM32] 8-70 fmsubs: opcd 59, frt 1, fra 2, frb 3, frc 4, xo 28, Rc 0" },
	{ 0xEFFEEF39UL, DEC_BOTH, "fmsubs.\t%f31, %f30, %f28, %f29",
	  "[PEM32] 8-70 fmsubs: opcd 59, frt 31, fra 30, frb 29, frc 28, xo 28, Rc 1" },
	{ 0xEC22193EUL, DEC_BOTH, "fnmadds\t%f1, %f2, %f4, %f3",
	  "[PEM32] 8-76 fnmadds: opcd 59, frt 1, fra 2, frb 3, frc 4, xo 31, Rc 0" },
	{ 0xEFFEEF3FUL, DEC_BOTH, "fnmadds.\t%f31, %f30, %f28, %f29",
	  "[PEM32] 8-76 fnmadds: opcd 59, frt 31, fra 30, frb 29, frc 28, xo 31, Rc 1" },
	{ 0xEC22193CUL, DEC_BOTH, "fnmsubs\t%f1, %f2, %f4, %f3",
	  "[PEM32] 8-78 fnmsubs: opcd 59, frt 1, fra 2, frb 3, frc 4, xo 30, Rc 0" },
	{ 0xEFFEEF3DUL, DEC_BOTH, "fnmsubs.\t%f31, %f30, %f28, %f29",
	  "[PEM32] 8-78 fnmsubs: opcd 59, frt 31, fra 30, frb 29, frc 28, xo 30, Rc 1" },
	{ 0xFC22192EUL, DEC_BOTH, "fsel\t%f1, %f2, %f4, %f3",
	  "[PEM32] 8-84 fsel: opcd 63, frt 1, fra 2, frb 3, frc 4, xo 23, Rc 0" },
	{ 0xFFFEEF2FUL, DEC_BOTH, "fsel.\t%f31, %f30, %f28, %f29",
	  "[PEM32] 8-84 fsel: opcd 63, frt 31, fra 30, frb 29, frc 28, xo 23, Rc 1" },
	{ 0xFC20182CUL, DEC_BOTH, "fsqrt\t%f1, %f3",
	  "[PEM32] 8-85 fsqrt: opcd 63, frt 1, fra 0, frb 3, frc 0, xo 22, Rc 0" },
	{ 0xFFE0E82DUL, DEC_BOTH, "fsqrt.\t%f31, %f29",
	  "[PEM32] 8-85 fsqrt: opcd 63, frt 31, fra 0, frb 29, frc 0, xo 22, Rc 1" },
	{ 0xEC20182CUL, DEC_BOTH, "fsqrts\t%f1, %f3",
	  "[PEM32] 8-86 fsqrts: opcd 59, frt 1, fra 0, frb 3, frc 0, xo 22, Rc 0" },
	{ 0xEFE0E82DUL, DEC_BOTH, "fsqrts.\t%f31, %f29",
	  "[PEM32] 8-86 fsqrts: opcd 59, frt 31, fra 0, frb 29, frc 0, xo 22, Rc 1" },
	{ 0xEC201830UL, DEC_BOTH, "fres\t%f1, %f3",
	  "[PEM32] 8-79 fres: opcd 59, frt 1, fra 0, frb 3, frc 0, xo 24, Rc 0" },
	{ 0xEFE0E831UL, DEC_BOTH, "fres.\t%f31, %f29",
	  "[PEM32] 8-79 fres: opcd 59, frt 31, fra 0, frb 29, frc 0, xo 24, Rc 1" },
	{ 0xFC201834UL, DEC_BOTH, "frsqrte\t%f1, %f3",
	  "[PEM32] 8-82 frsqrte: opcd 63, frt 1, fra 0, frb 3, frc 0, xo 26, Rc 0" },
	{ 0xFFE0E835UL, DEC_BOTH, "frsqrte.\t%f31, %f29",
	  "[PEM32] 8-82 frsqrte: opcd 63, frt 31, fra 0, frb 29, frc 0, xo 26, Rc 1" },
	{ 0xFC201850UL, DEC_BOTH, "fneg\t%f1, %f3",
	  "[PEM32] 8-74 fneg: opcd 63, f1 1, f2 0, f3 3, xo 40, Rc 0" },
	{ 0xFFE0E851UL, DEC_BOTH, "fneg.\t%f31, %f29",
	  "[PEM32] 8-74 fneg: opcd 63, f1 31, f2 0, f3 29, xo 40, Rc 1" },
	{ 0xFC201A10UL, DEC_BOTH, "fabs\t%f1, %f3",
	  "[PEM32] 8-57 fabs: opcd 63, f1 1, f2 0, f3 3, xo 264, Rc 0" },
	{ 0xFFE0EA11UL, DEC_BOTH, "fabs.\t%f31, %f29",
	  "[PEM32] 8-57 fabs: opcd 63, f1 31, f2 0, f3 29, xo 264, Rc 1" },
	{ 0xFC201910UL, DEC_BOTH, "fnabs\t%f1, %f3",
	  "[PEM32] 8-73 fnabs: opcd 63, f1 1, f2 0, f3 3, xo 136, Rc 0" },
	{ 0xFFE0E911UL, DEC_BOTH, "fnabs.\t%f31, %f29",
	  "[PEM32] 8-73 fnabs: opcd 63, f1 31, f2 0, f3 29, xo 136, Rc 1" },
	{ 0xFC201890UL, DEC_BOTH, "fmr\t%f1, %f3",
	  "[PEM32] 8-68 fmr: opcd 63, f1 1, f2 0, f3 3, xo 72, Rc 0" },
	{ 0xFFE0E891UL, DEC_BOTH, "fmr.\t%f31, %f29",
	  "[PEM32] 8-68 fmr: opcd 63, f1 31, f2 0, f3 29, xo 72, Rc 1" },
	{ 0xFC201818UL, DEC_BOTH, "frsp\t%f1, %f3",
	  "[PEM32] 8-81 frsp: opcd 63, f1 1, f2 0, f3 3, xo 12, Rc 0" },
	{ 0xFFE0E819UL, DEC_BOTH, "frsp.\t%f31, %f29",
	  "[PEM32] 8-81 frsp: opcd 63, f1 31, f2 0, f3 29, xo 12, Rc 1" },
	{ 0xFC20181CUL, DEC_BOTH, "fctiw\t%f1, %f3",
	  "[PEM32] 8-62 fctiw: opcd 63, f1 1, f2 0, f3 3, xo 14, Rc 0" },
	{ 0xFFE0E81DUL, DEC_BOTH, "fctiw.\t%f31, %f29",
	  "[PEM32] 8-62 fctiw: opcd 63, f1 31, f2 0, f3 29, xo 14, Rc 1" },
	{ 0xFC20181EUL, DEC_BOTH, "fctiwz\t%f1, %f3",
	  "[PEM32] 8-63 fctiwz: opcd 63, f1 1, f2 0, f3 3, xo 15, Rc 0" },
	{ 0xFFE0E81FUL, DEC_BOTH, "fctiwz.\t%f31, %f29",
	  "[PEM32] 8-63 fctiwz: opcd 63, f1 31, f2 0, f3 29, xo 15, Rc 1" },
	{ 0xFC821800UL, DEC_BOTH, "fcmpu\t%cr1, %f2, %f3",
	  "[PEM32] 8-61 fcmpu: opcd 63, crfD 1, fra 2, frb 3, xo 0" },
	{ 0xFC1FF000UL, DEC_BOTH, "fcmpu\t%cr0, %f31, %f30",
	  "[PEM32] 8-61 fcmpu: opcd 63, crfD 0, fra 31, frb 30, xo 0" },
	{ 0xFF042840UL, DEC_BOTH, "fcmpo\t%cr6, %f4, %f5",
	  "[PEM32] 8-60 fcmpo: opcd 63, crfD 6, fra 4, frb 5, xo 32" },
	{ 0xFC60048EUL, DEC_BOTH, "mffs\t%f3",
	  "[PEM32] 8-125 mffs: opcd 63, f1 3, f2 0, f3 0, xo 583, Rc 0" },
	{ 0xFFE0048FUL, DEC_BOTH, "mffs.\t%f31",
	  "[PEM32] 8-125 mffs: opcd 63, f1 31, f2 0, f3 0, xo 583, Rc 1" },
	{ 0xFDFE1D8EUL, DEC_BOTH, "mtfsf\t255, %f3",
	  "[PEM32] 8-136 mtfsf: opcd 63, FM 0xFF, frb 3, xo 711" },
	{ 0xFC022D8FUL, DEC_BOTH, "mtfsf.\t1, %f5",
	  "[PEM32] 8-136 mtfsf: opcd 63, FM 0x01, frb 5, xo 711, Rc 1" },
	{ 0xFD80910CUL, DEC_BOTH, "mtfsfi\t%cr3, 9",
	  "[PEM32] 8-137 mtfsfi: opcd 63, crfD 3, IMM 9, xo 134" },
	{ 0xFC00F10DUL, DEC_BOTH, "mtfsfi.\t%cr0, 15",
	  "[PEM32] 8-137 mtfsfi: opcd 63, crfD 0, IMM 15, xo 134, Rc 1" },
	{ 0xFFE0008CUL, DEC_BOTH, "mtfsb0\t31",
	  "[PEM32] 8-134 mtfsb0: opcd 63, crbD 31, xo 70" },
	{ 0xFFE0008DUL, DEC_BOTH, "mtfsb0.\t31",
	  "[PEM32] 8-134 mtfsb0: opcd 63, crbD 31, xo 70, Rc 1" },
	{ 0xFCE0004DUL, DEC_BOTH, "mtfsb1.\t7",
	  "[PEM32] 8-135 mtfsb1: opcd 63, crbD 7, xo 38, Rc 1" },
	{ 0xFD140080UL, DEC_BOTH, "mcrfs\t%cr2, %cr5",
	  "[PEM32] 8-122 mcrfs: opcd 63, crfD 2, crfS 5, xo 64" },
	{ 0xFD54FD8EUL, DEC_BOTH, "mtfsf\t170, %f31",
	  "[PEM32] 8-136 mtfsf: opcd 63, FM 0xAA, frb 31, xo 711" },
	{ 0xFCAA858EUL, DEC_BOTH, "mtfsf\t85, %f16",
	  "[PEM32] 8-136 mtfsf: opcd 63, FM 0x55, frb 16, xo 711" },
	{ 0xFF80110CUL, DEC_BOTH, "mtfsfi\t%cr7, 1",
	  "[PEM32] 8-137 mtfsfi: opcd 63, crfD 7, IMM 1, xo 134" },
	{ 0xFC20008CUL, DEC_BOTH, "mtfsb0\t1",
	  "[PEM32] 8-134 mtfsb0: opcd 63, crbD 1, xo 70" },
	{ 0xFE00004CUL, DEC_BOTH, "mtfsb1\t16",
	  "[PEM32] 8-135 mtfsb1: opcd 63, crbD 16, xo 38" },
	{ 0, 0, NULL, NULL }
};

/*
 * The boundaries of the simplified mnemonics.
 *
 * Values referenced: [PEM32] Appendix F sections F.2 to F.6 (the extended
 * mnemonics and the instruction each stands for), and the table of extended
 * mnemonics this decoder writes (see the header of ppcdec.c).
 */
static const struct simplified_vector simplified_vectors[] = {
	{ 0x5464003EUL, "rlwinm\t%r4, %r3, 0, 0, 31", "rlwinm\t%r4, %r3, 0, 0, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 0, me 31, Rc 0" },
	{ 0x5464083CUL, "slwi\t%r4, %r3, 1", "slwi\t%r4, %r3, 1",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 1, mb 0, me 30, Rc 0" },
	{ 0x5464F800UL, "slwi\t%r4, %r3, 31", "slwi\t%r4, %r3, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 31, mb 0, me 0, Rc 0" },
	{ 0x5464083AUL, "rlwinm\t%r4, %r3, 1, 0, 29", "rlwinm\t%r4, %r3, 1, 0, 29",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 1, mb 0, me 29, Rc 0" },
	{ 0x5464F802UL, "rlwinm\t%r4, %r3, 31, 0, 1", "rlwinm\t%r4, %r3, 31, 0, 1",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 31, mb 0, me 1, Rc 0" },
	{ 0x54642874UL, "rlwinm\t%r4, %r3, 5, 1, 26", "rlwinm\t%r4, %r3, 5, 1, 26",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 5, mb 1, me 26, Rc 0" },
	{ 0x5464F87EUL, "srwi\t%r4, %r3, 1", "srwi\t%r4, %r3, 1",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 31, mb 1, me 31, Rc 0" },
	{ 0x54640FFEUL, "srwi\t%r4, %r3, 31", "srwi\t%r4, %r3, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 1, mb 31, me 31, Rc 0" },
	{ 0x5464F8BEUL, "rlwinm\t%r4, %r3, 31, 2, 31", "rlwinm\t%r4, %r3, 31, 2, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 31, mb 2, me 31, Rc 0" },
	{ 0x5464F07EUL, "rlwinm\t%r4, %r3, 30, 1, 31", "rlwinm\t%r4, %r3, 30, 1, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 30, mb 1, me 31, Rc 0" },
	{ 0x5464F87CUL, "rlwinm\t%r4, %r3, 31, 1, 30", "rlwinm\t%r4, %r3, 31, 1, 30",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 31, mb 1, me 30, Rc 0" },
	{ 0x5464007EUL, "clrlwi\t%r4, %r3, 1", "clrlwi\t%r4, %r3, 1",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 1, me 31, Rc 0" },
	{ 0x546407FEUL, "clrlwi\t%r4, %r3, 31", "clrlwi\t%r4, %r3, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 31, me 31, Rc 0" },
	{ 0x5464007CUL, "rlwinm\t%r4, %r3, 0, 1, 30", "rlwinm\t%r4, %r3, 0, 1, 30",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 1, me 30, Rc 0" },
	{ 0x5464087EUL, "rlwinm\t%r4, %r3, 1, 1, 31", "rlwinm\t%r4, %r3, 1, 1, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 1, mb 1, me 31, Rc 0" },
	{ 0x5464003CUL, "clrrwi\t%r4, %r3, 1", "clrrwi\t%r4, %r3, 1",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 0, me 30, Rc 0" },
	{ 0x54640000UL, "clrrwi\t%r4, %r3, 31", "clrrwi\t%r4, %r3, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 0, me 0, Rc 0" },
	{ 0x5464083CUL, "slwi\t%r4, %r3, 1", "slwi\t%r4, %r3, 1",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 1, mb 0, me 30, Rc 0" },
	{ 0x54640040UL, "rlwinm\t%r4, %r3, 0, 1, 0", "rlwinm\t%r4, %r3, 0, 1, 0",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 1, me 0, Rc 0" },
	{ 0x5464083EUL, "rotlwi\t%r4, %r3, 1", "rotlwi\t%r4, %r3, 1",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 1, mb 0, me 31, Rc 0" },
	{ 0x5464F83EUL, "rotlwi\t%r4, %r3, 31", "rotlwi\t%r4, %r3, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 31, mb 0, me 31, Rc 0" },
	{ 0x5464003EUL, "rlwinm\t%r4, %r3, 0, 0, 31", "rlwinm\t%r4, %r3, 0, 0, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 0, me 31, Rc 0" },
	{ 0x5464103BUL, "slwi.\t%r4, %r3, 2", "slwi.\t%r4, %r3, 2",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 2, mb 0, me 29, Rc 1" },
	{ 0x54640001UL, "clrrwi.\t%r4, %r3, 31", "clrrwi.\t%r4, %r3, 31",
	  "[PEM32] 8-157 rlwinm: opcd 21, rs 3, ra 4, sh/rb 0, mb 0, me 0, Rc 1" },
	{ 0x786407E4UL, "rldicr\t%r4, %r3, 0, 63", NULL,
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 63 (field 63), xo 1, Rc 0" },
	{ 0x78640FA4UL, "sldi\t%r4, %r3, 1", NULL,
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 1 (sh0:4=1 sh5=0), mb/me 62 (field 61), xo 1, Rc 0" },
	{ 0x7864F806UL, "sldi\t%r4, %r3, 63", NULL,
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 63 (sh0:4=31 sh5=1), mb/me 0 (field 0), xo 1, Rc 0" },
	{ 0x78640F64UL, "rldicr\t%r4, %r3, 1, 61", NULL,
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 1 (sh0:4=1 sh5=0), mb/me 61 (field 59), xo 1, Rc 0" },
	{ 0x7864F846UL, "rldicr\t%r4, %r3, 63, 1", NULL,
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 63 (sh0:4=31 sh5=1), mb/me 1 (field 2), xo 1, Rc 0" },
	{ 0x786407A4UL, "clrrdi\t%r4, %r3, 1", NULL,
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 62 (field 61), xo 1, Rc 0" },
	{ 0x78640004UL, "clrrdi\t%r4, %r3, 63", NULL,
	  "[PEM64] p473 rldicr: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 0 (field 0), xo 1, Rc 0" },
	{ 0x78640000UL, "rldicl\t%r4, %r3, 0, 0", NULL,
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 0 (field 0), xo 0, Rc 0" },
	{ 0x7864F842UL, "srdi\t%r4, %r3, 1", NULL,
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 63 (sh0:4=31 sh5=1), mb/me 1 (field 2), xo 0, Rc 0" },
	{ 0x78640FE0UL, "srdi\t%r4, %r3, 63", NULL,
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 1 (sh0:4=1 sh5=0), mb/me 63 (field 63), xo 0, Rc 0" },
	{ 0x7864F042UL, "rldicl\t%r4, %r3, 62, 1", NULL,
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 62 (sh0:4=30 sh5=1), mb/me 1 (field 2), xo 0, Rc 0" },
	{ 0x78640FA0UL, "rldicl\t%r4, %r3, 1, 62", NULL,
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 1 (sh0:4=1 sh5=0), mb/me 62 (field 61), xo 0, Rc 0" },
	{ 0x78640040UL, "clrldi\t%r4, %r3, 1", NULL,
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 1 (field 2), xo 0, Rc 0" },
	{ 0x786407E0UL, "clrldi\t%r4, %r3, 63", NULL,
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 0 (sh0:4=0 sh5=0), mb/me 63 (field 63), xo 0, Rc 0" },
	{ 0x78640023UL, "srdi.\t%r4, %r3, 32", NULL,
	  "[PEM64] p472 rldicl: opcd 30, rs 3, ra 4, sh 32 (sh0:4=0 sh5=1), mb/me 32 (field 1), xo 0, Rc 1" },
	{ 0x2C030007UL, "cmpwi\t%r3, 7", "cmpwi\t%r3, 7",
	  "[PEM32] 8-29 cmpi: opcd 11, crfD 0, L 0, ra 3, imm 0x7" },
	{ 0x2C830007UL, "cmpwi\t%cr1, %r3, 7", "cmpwi\t%cr1, %r3, 7",
	  "[PEM32] 8-29 cmpi: opcd 11, crfD 1, L 0, ra 3, imm 0x7" },
	{ 0x2F830007UL, "cmpwi\t%cr7, %r3, 7", "cmpwi\t%cr7, %r3, 7",
	  "[PEM32] 8-29 cmpi: opcd 11, crfD 7, L 0, ra 3, imm 0x7" },
	{ 0x2C230007UL, "cmpdi\t%r3, 7", NULL,
	  "[PEM64] p325 cmpi: opcd 11, crfD 0, L 1, ra 3, imm 0x7" },
	{ 0x2FA30007UL, "cmpdi\t%cr7, %r3, 7", NULL,
	  "[PEM64] p325 cmpi: opcd 11, crfD 7, L 1, ra 3, imm 0x7" },
	{ 0x28030007UL, "cmplwi\t%r3, 7", "cmplwi\t%r3, 7",
	  "[PEM32] 8-31 cmpli: opcd 10, crfD 0, L 0, ra 3, imm 0x7" },
	{ 0x2A030007UL, "cmplwi\t%cr4, %r3, 7", "cmplwi\t%cr4, %r3, 7",
	  "[PEM32] 8-31 cmpli: opcd 10, crfD 4, L 0, ra 3, imm 0x7" },
	{ 0x28230007UL, "cmpldi\t%r3, 7", NULL,
	  "[PEM64] p327 cmpli: opcd 10, crfD 0, L 1, ra 3, imm 0x7" },
	{ 0x7C032000UL, "cmpw\t%r3, %r4", "cmpw\t%r3, %r4",
	  "[PEM32] 8-28 cmp: opcd 31, crfD 0, L 0, ra 3, rb 4, xo 0" },
	{ 0x7D832000UL, "cmpw\t%cr3, %r3, %r4", "cmpw\t%cr3, %r3, %r4",
	  "[PEM32] 8-28 cmp: opcd 31, crfD 3, L 0, ra 3, rb 4, xo 0" },
	{ 0x7C232000UL, "cmpd\t%r3, %r4", NULL,
	  "[PEM64] p324 cmp: opcd 31, crfD 0, L 1, ra 3, rb 4, xo 0" },
	{ 0x7C032040UL, "cmplw\t%r3, %r4", "cmplw\t%r3, %r4",
	  "[PEM32] 8-30 cmpl: opcd 31, crfD 0, L 0, ra 3, rb 4, xo 32" },
	{ 0x7F032040UL, "cmplw\t%cr6, %r3, %r4", "cmplw\t%cr6, %r3, %r4",
	  "[PEM32] 8-30 cmpl: opcd 31, crfD 6, L 0, ra 3, rb 4, xo 32" },
	{ 0x7C232040UL, "cmpld\t%r3, %r4", NULL,
	  "[PEM64] p326 cmpl: opcd 31, crfD 0, L 1, ra 3, rb 4, xo 32" },
	{ 0x7D232040UL, "cmpld\t%cr2, %r3, %r4", NULL,
	  "[PEM64] p326 cmpl: opcd 31, crfD 2, L 1, ra 3, rb 4, xo 32" },
	{ 0x41800008UL, "blt\t.+8", "blt\t.+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 0, BD 8 (0x8), AA 0, LK 0" },
	{ 0x41830008UL, "bun\t.+8", "bun\t.+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 3, BD 8 (0x8), AA 0, LK 0" },
	{ 0x40800008UL, "bge\t.+8", "bge\t.+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 0, BD 8 (0x8), AA 0, LK 0" },
	{ 0x40830008UL, "bnu\t.+8", "bnu\t.+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 3, BD 8 (0x8), AA 0, LK 0" },
	{ 0x41840008UL, "blt\t%cr1, .+8", "blt\t%cr1, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 4, BD 8 (0x8), AA 0, LK 0" },
	{ 0x409F0008UL, "bnu\t%cr7, .+8", "bnu\t%cr7, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 4, BI 31, BD 8 (0x8), AA 0, LK 0" },
	{ 0x41A20008UL, "bc\t13, 2, .+8", "bc\t13, 2, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 13, BI 2, BD 8 (0x8), AA 0, LK 0" },
	{ 0x40A20008UL, "bc\t5, 2, .+8", "bc\t5, 2, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 5, BI 2, BD 8 (0x8), AA 0, LK 0" },
	{ 0x41C20008UL, "bc\t14, 2, .+8", "bc\t14, 2, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 14, BI 2, BD 8 (0x8), AA 0, LK 0" },
	{ 0x41620008UL, "bc\t11, 2, .+8", "bc\t11, 2, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 11, BI 2, BD 8 (0x8), AA 0, LK 0" },
	{ 0x43820008UL, "bc\t28, 2, .+8", "bc\t28, 2, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 28, BI 2, BD 8 (0x8), AA 0, LK 0" },
	{ 0x41820009UL, "bcl\t12, 2, .+8", "bcl\t12, 2, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 2, BD 8 (0x8), AA 0, LK 1" },
	{ 0x4182000AUL, "bca\t12, 2, 8", "bca\t12, 2, 8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 12, BI 2, BD 8 (0x8), AA 1, LK 0" },
	{ 0x42800008UL, "bc\t20, 0, .+8", "bc\t20, 0, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 20, BI 0, BD 8 (0x8), AA 0, LK 0" },
	{ 0x40000008UL, "bc\t0, 0, .+8", "bc\t0, 0, .+8",
	  "[PEM32] 8-22 bcx: opcd 16, BO 0, BI 0, BD 8 (0x8), AA 0, LK 0" },
	{ 0x4E800020UL, "blr", "blr",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 20, BI/crbA 0, xo 16, LK 0" },
	{ 0x4E810020UL, "bclr\t20, 1", "bclr\t20, 1",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 20, BI/crbA 1, xo 16, LK 0" },
	{ 0x4EA00020UL, "bclr\t21, 0", "bclr\t21, 0",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 21, BI/crbA 0, xo 16, LK 0" },
	{ 0x4E800021UL, "bclrl\t20, 0", "bclrl\t20, 0",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 20, BI/crbA 0, xo 16, LK 1" },
	{ 0x4D860020UL, "beqlr\t%cr1", "beqlr\t%cr1",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 12, BI/crbA 6, xo 16, LK 0" },
	{ 0x4DA60020UL, "bclr\t13, 6", "bclr\t13, 6",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 13, BI/crbA 6, xo 16, LK 0" },
	{ 0x4C820020UL, "bnelr", "bnelr",
	  "[PEM32] 8-26 bclrx: opcd 19, BO/crbD 4, BI/crbA 2, xo 16, LK 0" },
	{ 0x4E800420UL, "bctr", "bctr",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 20, BI/crbA 0, xo 528, LK 0" },
	{ 0x4E800421UL, "bctrl", "bctrl",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 20, BI/crbA 0, xo 528, LK 1" },
	{ 0x4E810421UL, "bcctrl\t20, 1", "bcctrl\t20, 1",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 20, BI/crbA 1, xo 528, LK 1" },
	{ 0x4EA00420UL, "bcctr\t21, 0", "bcctr\t21, 0",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 21, BI/crbA 0, xo 528, LK 0" },
	{ 0x4D820420UL, "bcctr\t12, 2", "bcctr\t12, 2",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 12, BI/crbA 2, xo 528, LK 0" },
	{ 0x4C8A0420UL, "bcctr\t4, 10", "bcctr\t4, 10",
	  "[PEM32] 8-24 bcctrx: opcd 19, BO/crbD 4, BI/crbA 10, xo 528, LK 0" },
	{ 0x7C6102A6UL, "mfxer\t%r3", "mfxer\t%r3",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 3, spr/tbr 1 (field halves swapped: 1||0 = 0x20), xo 339" },
	{ 0x7C6103A6UL, "mtxer\t%r3", "mtxer\t%r3",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 3, spr/tbr 1 (field halves swapped: 1||0 = 0x20), xo 467" },
	{ 0x7C6802A6UL, "mflr\t%r3", "mflr\t%r3",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 3, spr/tbr 8 (field halves swapped: 8||0 = 0x100), xo 339" },
	{ 0x7C6803A6UL, "mtlr\t%r3", "mtlr\t%r3",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 3, spr/tbr 8 (field halves swapped: 8||0 = 0x100), xo 467" },
	{ 0x7C6902A6UL, "mfctr\t%r3", "mfctr\t%r3",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 3, spr/tbr 9 (field halves swapped: 9||0 = 0x120), xo 339" },
	{ 0x7C6903A6UL, "mtctr\t%r3", "mtctr\t%r3",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 3, spr/tbr 9 (field halves swapped: 9||0 = 0x120), xo 467" },
	{ 0x7C6002A6UL, "mfspr\t%r3, 0", "mfspr\t%r3, 0",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 3, spr/tbr 0 (field halves swapped: 0||0 = 0x0), xo 339" },
	{ 0x7C6003A6UL, "mtspr\t0, %r3", "mtspr\t0, %r3",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 3, spr/tbr 0 (field halves swapped: 0||0 = 0x0), xo 467" },
	{ 0x7C6202A6UL, "mfspr\t%r3, 2", "mfspr\t%r3, 2",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 3, spr/tbr 2 (field halves swapped: 2||0 = 0x40), xo 339" },
	{ 0x7C6203A6UL, "mtspr\t2, %r3", "mtspr\t2, %r3",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 3, spr/tbr 2 (field halves swapped: 2||0 = 0x40), xo 467" },
	{ 0x7C6702A6UL, "mfspr\t%r3, 7", "mfspr\t%r3, 7",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 3, spr/tbr 7 (field halves swapped: 7||0 = 0xE0), xo 339" },
	{ 0x7C6703A6UL, "mtspr\t7, %r3", "mtspr\t7, %r3",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 3, spr/tbr 7 (field halves swapped: 7||0 = 0xE0), xo 467" },
	{ 0x7C6A02A6UL, "mfspr\t%r3, 10", "mfspr\t%r3, 10",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 3, spr/tbr 10 (field halves swapped: 10||0 = 0x140), xo 339" },
	{ 0x7C6A03A6UL, "mtspr\t10, %r3", "mtspr\t10, %r3",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 3, spr/tbr 10 (field halves swapped: 10||0 = 0x140), xo 467" },
	{ 0x7C7202A6UL, "mfspr\t%r3, 18", "mfspr\t%r3, 18",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 3, spr/tbr 18 (field halves swapped: 18||0 = 0x240), xo 339" },
	{ 0x7C7203A6UL, "mtspr\t18, %r3", "mtspr\t18, %r3",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 3, spr/tbr 18 (field halves swapped: 18||0 = 0x240), xo 467" },
	{ 0x7C7302A6UL, "mfspr\t%r3, 19", "mfspr\t%r3, 19",
	  "[PEM32] 8-127 mfspr: opcd 31, rt/rs 3, spr/tbr 19 (field halves swapped: 19||0 = 0x260), xo 339" },
	{ 0x7C7303A6UL, "mtspr\t19, %r3", "mtspr\t19, %r3",
	  "[PEM32] 8-139 mtspr: opcd 31, rt/rs 3, spr/tbr 19 (field halves swapped: 19||0 = 0x260), xo 467" },
	{ 0x7FE00008UL, "trap", "trap",
	  "[PEM32] 8-202 tw: opcd 31, f1 31, f2 0, f3 0, xo 4, Rc 0" },
	{ 0x7FE00808UL, "tw\t31, %r0, %r1", "tw\t31, %r0, %r1",
	  "[PEM32] 8-202 tw: opcd 31, f1 31, f2 0, f3 1, xo 4, Rc 0" },
	{ 0x7FE10008UL, "tw\t31, %r1, %r0", "tw\t31, %r1, %r0",
	  "[PEM32] 8-202 tw: opcd 31, f1 31, f2 1, f3 0, xo 4, Rc 0" },
	{ 0x7FC00008UL, "tw\t30, %r0, %r0", "tw\t30, %r0, %r0",
	  "[PEM32] 8-202 tw: opcd 31, f1 30, f2 0, f3 0, xo 4, Rc 0" },
	{ 0x7C000008UL, "tw\t0, %r0, %r0", "tw\t0, %r0, %r0",
	  "[PEM32] 8-202 tw: opcd 31, f1 0, f2 0, f3 0, xo 4, Rc 0" },
	{ 0x4CA52A42UL, "crset\t5", "crset\t5",
	  "[PEM32] 8-35 creqv: opcd 19, crbD 5, crbA 5, crbB 5, xo 289" },
	{ 0x4CA53242UL, "creqv\t5, 5, 6", "creqv\t5, 5, 6",
	  "[PEM32] 8-35 creqv: opcd 19, crbD 5, crbA 5, crbB 6, xo 289" },
	{ 0x4CA62A42UL, "creqv\t5, 6, 5", "creqv\t5, 6, 5",
	  "[PEM32] 8-35 creqv: opcd 19, crbD 5, crbA 6, crbB 5, xo 289" },
	{ 0x4CC52A42UL, "creqv\t6, 5, 5", "creqv\t6, 5, 5",
	  "[PEM32] 8-35 creqv: opcd 19, crbD 6, crbA 5, crbB 5, xo 289" },
	{ 0x4CA52982UL, "crclr\t5", "crclr\t5",
	  "[PEM32] 8-40 crxor: opcd 19, crbD 5, crbA 5, crbB 5, xo 193" },
	{ 0x4CA53182UL, "crxor\t5, 5, 6", "crxor\t5, 5, 6",
	  "[PEM32] 8-40 crxor: opcd 19, crbD 5, crbA 5, crbB 6, xo 193" },
	{ 0x4CA52A02UL, "crand\t5, 5, 5", "crand\t5, 5, 5",
	  "[PEM32] 8-33 crand: opcd 19, crbD 5, crbA 5, crbB 5, xo 257" },
	{ 0x4CA52B82UL, "cror\t5, 5, 5", "cror\t5, 5, 5",
	  "[PEM32] 8-38 cror: opcd 19, crbD 5, crbA 5, crbB 5, xo 449" },
	{ 0x7C0004ACUL, "sync", "sync",
	  "[PEM32] 8-198 sync: opcd 31, L 0, xo 598" },
	{ 0x7C2004ACUL, "lwsync", NULL,
	  "[PEM64] p532 sync: opcd 31, L 1, xo 598" },
	{ 0x38600007UL, "li\t%r3, 7", "li\t%r3, 7",
	  "[PEM32] 8-11 addi: opcd 14, rt/rs 3, ra 0, imm 0x7" },
	{ 0x38610007UL, "addi\t%r3, %r1, 7", "addi\t%r3, %r1, 7",
	  "[PEM32] 8-11 addi: opcd 14, rt/rs 3, ra 1, imm 0x7" },
	{ 0x3C600007UL, "lis\t%r3, 7", "lis\t%r3, 7",
	  "[PEM32] 8-14 addis: opcd 15, rt/rs 3, ra 0, imm 0x7" },
	{ 0x3C610007UL, "addis\t%r3, %r1, 7", "addis\t%r3, %r1, 7",
	  "[PEM32] 8-14 addis: opcd 15, rt/rs 3, ra 1, imm 0x7" },
	{ 0x7CA62B78UL, "mr\t%r6, %r5", "mr\t%r6, %r5",
	  "[PEM32] 8-151 or: opcd 31, f1 5, f2 6, f3 5, xo 444, Rc 0" },
	{ 0x7CA63B78UL, "or\t%r6, %r5, %r7", "or\t%r6, %r5, %r7",
	  "[PEM32] 8-151 or: opcd 31, f1 5, f2 6, f3 7, xo 444, Rc 0" },
	{ 0x7CA628F8UL, "not\t%r6, %r5", "not\t%r6, %r5",
	  "[PEM32] 8-150 nor: opcd 31, f1 5, f2 6, f3 5, xo 124, Rc 0" },
	{ 0x7CA638F8UL, "nor\t%r6, %r5, %r7", "nor\t%r6, %r5, %r7",
	  "[PEM32] 8-150 nor: opcd 31, f1 5, f2 6, f3 7, xo 124, Rc 0" },
	{ 0x60000000UL, "nop", "nop",
	  "[PEM32] 8-153 ori: opcd 24, rt/rs 0, ra 0, imm 0x0" },
	{ 0x60000001UL, "ori\t%r0, %r0, 1", "ori\t%r0, %r0, 1",
	  "[PEM32] 8-153 ori: opcd 24, rt/rs 0, ra 0, imm 0x1" },
	{ 0x60200000UL, "ori\t%r0, %r1, 0", "ori\t%r0, %r1, 0",
	  "[PEM32] 8-153 ori: opcd 24, rt/rs 1, ra 0, imm 0x0" },
	{ 0x60010000UL, "ori\t%r1, %r0, 0", "ori\t%r1, %r0, 0",
	  "[PEM32] 8-153 ori: opcd 24, rt/rs 0, ra 1, imm 0x0" },
	{ 0, NULL, NULL, NULL }
};

/*
 * The words the decoder must refuse in both modes.
 *
 * Values referenced: [PEM32] and [PEM64] chapter 8 (the reserved fields of
 * each layout, and the "invalid form" notes of the update instructions and
 * bcctr), Appendix A Table A-2 (the unassigned opcodes).
 */
static const struct refused_word refused_words[] = {
	{ 0x00640008UL, "opcode 0 is not assigned" },
	{ 0x04640008UL, "opcode 1 is not assigned" },
	{ 0x10640008UL, "opcode 4 is the AltiVec group" },
	{ 0x14640008UL, "opcode 5 is not assigned" },
	{ 0x18640008UL, "opcode 6 is not assigned" },
	{ 0x24640008UL, "opcode 9 is not assigned" },
	{ 0x58640008UL, "opcode 22 is not assigned" },
	{ 0xB8640008UL, "lmw is outside the decoder" },
	{ 0xBC640008UL, "stmw is outside the decoder" },
	{ 0xE0640008UL, "opcode 56 is not assigned" },
	{ 0xE4640008UL, "opcode 57 is not assigned" },
	{ 0xF0640008UL, "opcode 60 is not assigned" },
	{ 0xF4640008UL, "opcode 61 is not assigned" },
	{ 0x44000022UL, "sc with a level field is not the plain system call" },
	{ 0x44000000UL, "sc needs bit 30" },
	{ 0x44000003UL, "sc with bit 31 set" },
	{ 0x44000402UL, "sc with a reserved bit set" },
	{ 0x46000002UL, "sc with a reserved bit set (bit 6)" },
	{ 0x4E800820UL, "bclr with BH set" },
	{ 0x4E802020UL, "bclr with a reserved bit in 16-18 set" },
	{ 0x4E801420UL, "bcctr with BH set" },
	{ 0x4C000420UL, "bcctr cannot decrement the count register (BO bit 2 clear)" },
	{ 0x4D030421UL, "bcctrl cannot decrement the count register" },
	{ 0x4E800064UL, "rfi is supervisor level" },
	{ 0x4E800004UL, "opcode 19 extended opcode 2 is not assigned" },
	{ 0x4E8000C8UL, "opcode 19 extended opcode 100 is not assigned" },
	{ 0x4C221843UL, "a condition register logical instruction with bit 31 set" },
	{ 0x4D540000UL, "mcrf with bit 9 set" },
	{ 0x4D340000UL, "mcrf with bit 10 set" },
	{ 0x4D160000UL, "mcrf with bit 14 set" },
	{ 0x4D150000UL, "mcrf with bit 15 set" },
	{ 0x4D140800UL, "mcrf with bit 20 set" },
	{ 0x4C01012CUL, "isync with a reserved field" },
	{ 0x84600008UL, "lwzu with rA = 0" },
	{ 0x84840008UL, "lwzu with rA = rD" },
	{ 0x94600008UL, "stwu with rA = 0" },
	{ 0xC4600008UL, "lfsu with rA = 0" },
	{ 0xDC600008UL, "stfdu with rA = 0" },
	{ 0xA4A50008UL, "lhzu with rA = rD" },
	{ 0xACA50008UL, "lhau with rA = rD" },
	{ 0x8CC60008UL, "lbzu with rA = rD" },
	{ 0x7C60286EUL, "lwzux with rA = 0" },
	{ 0x7C8428EEUL, "lbzux with rA = rD" },
	{ 0x7C80296EUL, "stwux with rA = 0" },
	{ 0x7C802CEEUL, "lfdux with rA = 0" },
	{ 0x2C430001UL, "cmpi with bit 9 set" },
	{ 0x7C432000UL, "cmp with bit 9 set" },
	{ 0x7C032001UL, "cmp with bit 31 set" },
	{ 0x7C610026UL, "mfcr with rA set" },
	{ 0x7C600826UL, "mfcr with rB set" },
	{ 0x7C7FF120UL, "mtcrf with bit 11 set (the one-field form)" },
	{ 0x7C6FF920UL, "mtcrf with bit 20 set" },
	{ 0x7C6428D0UL, "neg with rB set" },
	{ 0x7C642991UL, "subfze with rB set" },
	{ 0x7C642F74UL, "extsb with rB set" },
	{ 0x7C642834UL, "cntlzw with rB set" },
	{ 0x7C642FB4UL, "extsw with rB set (64-bit mode)" },
	{ 0x7C642C96UL, "mulhw with OE set" },
	{ 0x7C642C16UL, "mulhwu with OE set" },
	{ 0x7C64292CUL, "stwcx. needs bit 31 set" },
	{ 0x7C642829UL, "lwarx with bit 31 set" },
	{ 0x7C64282FUL, "lwzx with bit 31 set" },
	{ 0x7C64292FUL, "stwx with bit 31 set" },
	{ 0x7C642809UL, "tw with bit 31 set" },
	{ 0x7C642AA7UL, "mfspr with bit 31 set" },
	{ 0x7C6E42E6UL, "mftb of an undefined time base register" },
	{ 0x7C6002E6UL, "mftb of register 0" },
	{ 0x7C24286CUL, "dcbst with a reserved field set" },
	{ 0x7C242FECUL, "dcbz with a reserved field set" },
	{ 0x7C2006ACUL, "eieio with a reserved field set" },
	{ 0x7C4004ACUL, "sync with L = 2 (ptesync)" },
	{ 0x7C8004ACUL, "sync with a reserved bit set" },
	{ 0x7C0104ACUL, "sync with a reserved bit set (bit 15)" },
	{ 0x7D810400UL, "mcrxr with a reserved field set" },
	{ 0x7C642804UL, "opcode 31 extended opcode 2 is not assigned" },
	{ 0x7C6428CEUL, "lvx is AltiVec" },
	{ 0x7C6000A6UL, "mfmsr is supervisor level" },
	{ 0x7C600124UL, "mtmsr is supervisor level" },
	{ 0x7C001A64UL, "tlbie is supervisor level" },
	{ 0x7C642DAAUL, "stswi is outside the decoder" },
	{ 0x7C642C2AUL, "lswx is outside the decoder" },
	{ 0x7C642CAAUL, "lswi is outside the decoder" },
	{ 0x7C642A6CUL, "eciwx is not used" },
	{ 0x7C642802UL, "opcode 31 extended opcode 1 is not assigned" },
	{ 0x7C642FFEUL, "opcode 31 extended opcode 1023 is not assigned" },
	{ 0xFC22192AUL, "fadd with frC set" },
	{ 0xFC221932UL, "fmul with frB set" },
	{ 0xFC22192CUL, "fsqrt with frA and frC set" },
	{ 0xFC20192CUL, "fsqrt with frC set" },
	{ 0xEC201930UL, "fres with frC set" },
	{ 0xFC221A10UL, "fabs with frA set" },
	{ 0xFC221890UL, "fmr with frA set" },
	{ 0xFC221818UL, "frsp with frA set" },
	{ 0xFCC21800UL, "fcmpu with bit 9 set" },
	{ 0xFCA21800UL, "fcmpu with bit 10 set" },
	{ 0xFC821801UL, "fcmpu with bit 31 set" },
	{ 0xFC61048EUL, "mffs with frA set" },
	{ 0xFE001D8EUL, "mtfsf with bit 6 set" },
	{ 0xFDFF1D8EUL, "mtfsf with bit 15 set" },
	{ 0xFD80990CUL, "mtfsfi with bit 20 set" },
	{ 0xFD81910CUL, "mtfsfi with bit 15 set" },
	{ 0xFFE0088CUL, "mtfsb0 with a reserved bit set" },
	{ 0xFD160080UL, "mcrfs with bit 14 set" },
	{ 0xFC642802UL, "opcode 63 extended opcode 1 is not assigned" },
	{ 0xFC642FD0UL, "opcode 63 extended opcode 1000 is not assigned" },
	{ 0xEC221926UL, "opcode 59 extended opcode 19 is not assigned" },
	{ 0xEC221934UL, "opcode 59 extended opcode 26 is not assigned" },
	{ 0xEC22192EUL, "opcode 59 has no fsel" },
	{ 0xE864000BUL, "opcode 58 extended opcode 3 is not assigned" },
	{ 0xF864000AUL, "opcode 62 extended opcode 2 is not assigned" },
	{ 0xF864000BUL, "opcode 62 extended opcode 3 is not assigned" },
	{ 0x78640014UL, "opcode 30 MD extended opcode 5 is not assigned" },
	{ 0x78640018UL, "opcode 30 MD extended opcode 6 is not assigned" },
	{ 0x7864001CUL, "opcode 30 MD extended opcode 7 is not assigned" },
	{ 0x78642814UL, "opcode 30 MDS extended opcode 10 is not assigned" },
	{ 0x7864281EUL, "opcode 30 MDS extended opcode 15 is not assigned" },
	{ 0x4E00012CUL, "isync with reserved bit 6 set" },
	{ 0x4D00012CUL, "isync with reserved bit 7 set" },
	{ 0x4C80012CUL, "isync with reserved bit 8 set" },
	{ 0x4C40012CUL, "isync with reserved bit 9 set" },
	{ 0x4C20012CUL, "isync with reserved bit 10 set" },
	{ 0x4C10012CUL, "isync with reserved bit 11 set" },
	{ 0x4C08012CUL, "isync with reserved bit 12 set" },
	{ 0x4C04012CUL, "isync with reserved bit 13 set" },
	{ 0x4C02012CUL, "isync with reserved bit 14 set" },
	{ 0x4C01012CUL, "isync with reserved bit 15 set" },
	{ 0x4C00812CUL, "isync with reserved bit 16 set" },
	{ 0x4C00412CUL, "isync with reserved bit 17 set" },
	{ 0x4C00212CUL, "isync with reserved bit 18 set" },
	{ 0x4C00112CUL, "isync with reserved bit 19 set" },
	{ 0x4C00092CUL, "isync with reserved bit 20 set" },
	{ 0x7E0006ACUL, "eieio with reserved bit 6 set" },
	{ 0x7D0006ACUL, "eieio with reserved bit 7 set" },
	{ 0x7C8006ACUL, "eieio with reserved bit 8 set" },
	{ 0x7C4006ACUL, "eieio with reserved bit 9 set" },
	{ 0x7C2006ACUL, "eieio with reserved bit 10 set" },
	{ 0x7C1006ACUL, "eieio with reserved bit 11 set" },
	{ 0x7C0806ACUL, "eieio with reserved bit 12 set" },
	{ 0x7C0406ACUL, "eieio with reserved bit 13 set" },
	{ 0x7C0206ACUL, "eieio with reserved bit 14 set" },
	{ 0x7C0106ACUL, "eieio with reserved bit 15 set" },
	{ 0x7C0086ACUL, "eieio with reserved bit 16 set" },
	{ 0x7C0046ACUL, "eieio with reserved bit 17 set" },
	{ 0x7C0026ACUL, "eieio with reserved bit 18 set" },
	{ 0x7C0016ACUL, "eieio with reserved bit 19 set" },
	{ 0x7C000EACUL, "eieio with reserved bit 20 set" },
	{ 0x7E0004ACUL, "sync with reserved bit 6 set" },
	{ 0x7D0004ACUL, "sync with reserved bit 7 set" },
	{ 0x7C8004ACUL, "sync with reserved bit 8 set" },
	{ 0x7C1004ACUL, "sync with reserved bit 11 set" },
	{ 0x7C0804ACUL, "sync with reserved bit 12 set" },
	{ 0x7C0404ACUL, "sync with reserved bit 13 set" },
	{ 0x7C0204ACUL, "sync with reserved bit 14 set" },
	{ 0x7C0104ACUL, "sync with reserved bit 15 set" },
	{ 0x7C0084ACUL, "sync with reserved bit 16 set" },
	{ 0x7C0044ACUL, "sync with reserved bit 17 set" },
	{ 0x7C0024ACUL, "sync with reserved bit 18 set" },
	{ 0x7C0014ACUL, "sync with reserved bit 19 set" },
	{ 0x7C000CACUL, "sync with reserved bit 20 set" },
	{ 0x4D540000UL, "mcrf with reserved bit 9 set" },
	{ 0x4D340000UL, "mcrf with reserved bit 10 set" },
	{ 0x4D160000UL, "mcrf with reserved bit 14 set" },
	{ 0x4D150000UL, "mcrf with reserved bit 15 set" },
	{ 0x4D148000UL, "mcrf with reserved bit 16 set" },
	{ 0x4D144000UL, "mcrf with reserved bit 17 set" },
	{ 0x4D142000UL, "mcrf with reserved bit 18 set" },
	{ 0x4D141000UL, "mcrf with reserved bit 19 set" },
	{ 0x4D140800UL, "mcrf with reserved bit 20 set" },
	{ 0x7DC00400UL, "mcrxr with reserved bit 9 set" },
	{ 0x7DA00400UL, "mcrxr with reserved bit 10 set" },
	{ 0x7D900400UL, "mcrxr with reserved bit 11 set" },
	{ 0x7D880400UL, "mcrxr with reserved bit 12 set" },
	{ 0x7D840400UL, "mcrxr with reserved bit 13 set" },
	{ 0x7D820400UL, "mcrxr with reserved bit 14 set" },
	{ 0x7D810400UL, "mcrxr with reserved bit 15 set" },
	{ 0x7D808400UL, "mcrxr with reserved bit 16 set" },
	{ 0x7D804400UL, "mcrxr with reserved bit 17 set" },
	{ 0x7D802400UL, "mcrxr with reserved bit 18 set" },
	{ 0x7D801400UL, "mcrxr with reserved bit 19 set" },
	{ 0x7D800C00UL, "mcrxr with reserved bit 20 set" },
	{ 0x7C700026UL, "mfcr with reserved bit 11 set" },
	{ 0x7C680026UL, "mfcr with reserved bit 12 set" },
	{ 0x7C640026UL, "mfcr with reserved bit 13 set" },
	{ 0x7C620026UL, "mfcr with reserved bit 14 set" },
	{ 0x7C610026UL, "mfcr with reserved bit 15 set" },
	{ 0x7C608026UL, "mfcr with reserved bit 16 set" },
	{ 0x7C604026UL, "mfcr with reserved bit 17 set" },
	{ 0x7C602026UL, "mfcr with reserved bit 18 set" },
	{ 0x7C601026UL, "mfcr with reserved bit 19 set" },
	{ 0x7C600826UL, "mfcr with reserved bit 20 set" },
	{ 0x7C7FF120UL, "mtcrf with reserved bit 11 set" },
	{ 0x7C6FF920UL, "mtcrf with reserved bit 20 set" },
	{ 0xFD540080UL, "mcrfs with reserved bit 9 set" },
	{ 0xFD340080UL, "mcrfs with reserved bit 10 set" },
	{ 0xFD160080UL, "mcrfs with reserved bit 14 set" },
	{ 0xFD150080UL, "mcrfs with reserved bit 15 set" },
	{ 0xFD148080UL, "mcrfs with reserved bit 16 set" },
	{ 0xFD144080UL, "mcrfs with reserved bit 17 set" },
	{ 0xFD142080UL, "mcrfs with reserved bit 18 set" },
	{ 0xFD141080UL, "mcrfs with reserved bit 19 set" },
	{ 0xFD140880UL, "mcrfs with reserved bit 20 set" },
	{ 0xFDC0910CUL, "mtfsfi with reserved bit 9 set" },
	{ 0xFDA0910CUL, "mtfsfi with reserved bit 10 set" },
	{ 0xFD90910CUL, "mtfsfi with reserved bit 11 set" },
	{ 0xFD88910CUL, "mtfsfi with reserved bit 12 set" },
	{ 0xFD84910CUL, "mtfsfi with reserved bit 13 set" },
	{ 0xFD82910CUL, "mtfsfi with reserved bit 14 set" },
	{ 0xFD81910CUL, "mtfsfi with reserved bit 15 set" },
	{ 0xFD80990CUL, "mtfsfi with reserved bit 20 set" },
	{ 0xFFF0008CUL, "mtfsb0 with reserved bit 11 set" },
	{ 0xFFE8008CUL, "mtfsb0 with reserved bit 12 set" },
	{ 0xFFE4008CUL, "mtfsb0 with reserved bit 13 set" },
	{ 0xFFE2008CUL, "mtfsb0 with reserved bit 14 set" },
	{ 0xFFE1008CUL, "mtfsb0 with reserved bit 15 set" },
	{ 0xFFE0808CUL, "mtfsb0 with reserved bit 16 set" },
	{ 0xFFE0408CUL, "mtfsb0 with reserved bit 17 set" },
	{ 0xFFE0208CUL, "mtfsb0 with reserved bit 18 set" },
	{ 0xFFE0108CUL, "mtfsb0 with reserved bit 19 set" },
	{ 0xFFE0088CUL, "mtfsb0 with reserved bit 20 set" },
	{ 0xFCF0004CUL, "mtfsb1 with reserved bit 11 set" },
	{ 0xFCE8004CUL, "mtfsb1 with reserved bit 12 set" },
	{ 0xFCE4004CUL, "mtfsb1 with reserved bit 13 set" },
	{ 0xFCE2004CUL, "mtfsb1 with reserved bit 14 set" },
	{ 0xFCE1004CUL, "mtfsb1 with reserved bit 15 set" },
	{ 0xFCE0804CUL, "mtfsb1 with reserved bit 16 set" },
	{ 0xFCE0404CUL, "mtfsb1 with reserved bit 17 set" },
	{ 0xFCE0204CUL, "mtfsb1 with reserved bit 18 set" },
	{ 0xFCE0104CUL, "mtfsb1 with reserved bit 19 set" },
	{ 0xFCE0084CUL, "mtfsb1 with reserved bit 20 set" },
	{ 0xFC70048EUL, "mffs with reserved bit 11 set" },
	{ 0xFC68048EUL, "mffs with reserved bit 12 set" },
	{ 0xFC64048EUL, "mffs with reserved bit 13 set" },
	{ 0xFC62048EUL, "mffs with reserved bit 14 set" },
	{ 0xFC61048EUL, "mffs with reserved bit 15 set" },
	{ 0xFC60848EUL, "mffs with reserved bit 16 set" },
	{ 0xFC60448EUL, "mffs with reserved bit 17 set" },
	{ 0xFC60248EUL, "mffs with reserved bit 18 set" },
	{ 0xFC60148EUL, "mffs with reserved bit 19 set" },
	{ 0xFC600C8EUL, "mffs with reserved bit 20 set" },
	{ 0xFFFE1D8EUL, "mtfsf with reserved bit 6 set" },
	{ 0xFDFF1D8EUL, "mtfsf with reserved bit 15 set" },
	{ 0xFCC21800UL, "fcmpu with reserved bit 9 set" },
	{ 0xFCA21800UL, "fcmpu with reserved bit 10 set" },
	{ 0xFCC21840UL, "fcmpo with reserved bit 9 set" },
	{ 0xFCA21840UL, "fcmpo with reserved bit 10 set" },
	{ 0x7CC32000UL, "cmpw with reserved bit 9 set" },
	{ 0x7CC32040UL, "cmplw with reserved bit 9 set" },
	{ 0x2CC30005UL, "cmpwi with reserved bit 9 set" },
	{ 0x28C30005UL, "cmplwi with reserved bit 9 set" },
	{ 0x4E808020UL, "bclr with reserved bit 16 set" },
	{ 0x4E804020UL, "bclr with reserved bit 17 set" },
	{ 0x4E802020UL, "bclr with reserved bit 18 set" },
	{ 0x4E801020UL, "bclr with reserved bit 19 set" },
	{ 0x4E800820UL, "bclr with reserved bit 20 set" },
	{ 0x4E808420UL, "bcctr with reserved bit 16 set" },
	{ 0x4E804420UL, "bcctr with reserved bit 17 set" },
	{ 0x4E802420UL, "bcctr with reserved bit 18 set" },
	{ 0x4E801420UL, "bcctr with reserved bit 19 set" },
	{ 0x4E800C20UL, "bcctr with reserved bit 20 set" },
	{ 0x7C6480D0UL, "neg with reserved bit 16 set" },
	{ 0x7C6440D0UL, "neg with reserved bit 17 set" },
	{ 0x7C6420D0UL, "neg with reserved bit 18 set" },
	{ 0x7C6410D0UL, "neg with reserved bit 19 set" },
	{ 0x7C6408D0UL, "neg with reserved bit 20 set" },
	{ 0x7C648194UL, "addze with reserved bit 16 set" },
	{ 0x7C644194UL, "addze with reserved bit 17 set" },
	{ 0x7C642194UL, "addze with reserved bit 18 set" },
	{ 0x7C641194UL, "addze with reserved bit 19 set" },
	{ 0x7C640994UL, "addze with reserved bit 20 set" },
	{ 0x7C6481D4UL, "addme with reserved bit 16 set" },
	{ 0x7C6441D4UL, "addme with reserved bit 17 set" },
	{ 0x7C6421D4UL, "addme with reserved bit 18 set" },
	{ 0x7C6411D4UL, "addme with reserved bit 19 set" },
	{ 0x7C6409D4UL, "addme with reserved bit 20 set" },
	{ 0x7C648190UL, "subfze with reserved bit 16 set" },
	{ 0x7C644190UL, "subfze with reserved bit 17 set" },
	{ 0x7C642190UL, "subfze with reserved bit 18 set" },
	{ 0x7C641190UL, "subfze with reserved bit 19 set" },
	{ 0x7C640990UL, "subfze with reserved bit 20 set" },
	{ 0x7C6481D0UL, "subfme with reserved bit 16 set" },
	{ 0x7C6441D0UL, "subfme with reserved bit 17 set" },
	{ 0x7C6421D0UL, "subfme with reserved bit 18 set" },
	{ 0x7C6411D0UL, "subfme with reserved bit 19 set" },
	{ 0x7C6409D0UL, "subfme with reserved bit 20 set" },
	{ 0x7C648774UL, "extsb with reserved bit 16 set" },
	{ 0x7C644774UL, "extsb with reserved bit 17 set" },
	{ 0x7C642774UL, "extsb with reserved bit 18 set" },
	{ 0x7C641774UL, "extsb with reserved bit 19 set" },
	{ 0x7C640F74UL, "extsb with reserved bit 20 set" },
	{ 0x7C648734UL, "extsh with reserved bit 16 set" },
	{ 0x7C644734UL, "extsh with reserved bit 17 set" },
	{ 0x7C642734UL, "extsh with reserved bit 18 set" },
	{ 0x7C641734UL, "extsh with reserved bit 19 set" },
	{ 0x7C640F34UL, "extsh with reserved bit 20 set" },
	{ 0x7C648034UL, "cntlzw with reserved bit 16 set" },
	{ 0x7C644034UL, "cntlzw with reserved bit 17 set" },
	{ 0x7C642034UL, "cntlzw with reserved bit 18 set" },
	{ 0x7C641034UL, "cntlzw with reserved bit 19 set" },
	{ 0x7C640834UL, "cntlzw with reserved bit 20 set" },
	{ 0xFC301A10UL, "fabs with reserved bit 11 set" },
	{ 0xFC281A10UL, "fabs with reserved bit 12 set" },
	{ 0xFC241A10UL, "fabs with reserved bit 13 set" },
	{ 0xFC221A10UL, "fabs with reserved bit 14 set" },
	{ 0xFC211A10UL, "fabs with reserved bit 15 set" },
	{ 0xFC301850UL, "fneg with reserved bit 11 set" },
	{ 0xFC281850UL, "fneg with reserved bit 12 set" },
	{ 0xFC241850UL, "fneg with reserved bit 13 set" },
	{ 0xFC221850UL, "fneg with reserved bit 14 set" },
	{ 0xFC211850UL, "fneg with reserved bit 15 set" },
	{ 0xFC301890UL, "fmr with reserved bit 11 set" },
	{ 0xFC281890UL, "fmr with reserved bit 12 set" },
	{ 0xFC241890UL, "fmr with reserved bit 13 set" },
	{ 0xFC221890UL, "fmr with reserved bit 14 set" },
	{ 0xFC211890UL, "fmr with reserved bit 15 set" },
	{ 0xFC301910UL, "fnabs with reserved bit 11 set" },
	{ 0xFC281910UL, "fnabs with reserved bit 12 set" },
	{ 0xFC241910UL, "fnabs with reserved bit 13 set" },
	{ 0xFC221910UL, "fnabs with reserved bit 14 set" },
	{ 0xFC211910UL, "fnabs with reserved bit 15 set" },
	{ 0xFC301818UL, "frsp with reserved bit 11 set" },
	{ 0xFC281818UL, "frsp with reserved bit 12 set" },
	{ 0xFC241818UL, "frsp with reserved bit 13 set" },
	{ 0xFC221818UL, "frsp with reserved bit 14 set" },
	{ 0xFC211818UL, "frsp with reserved bit 15 set" },
	{ 0xFC30181CUL, "fctiw with reserved bit 11 set" },
	{ 0xFC28181CUL, "fctiw with reserved bit 12 set" },
	{ 0xFC24181CUL, "fctiw with reserved bit 13 set" },
	{ 0xFC22181CUL, "fctiw with reserved bit 14 set" },
	{ 0xFC21181CUL, "fctiw with reserved bit 15 set" },
	{ 0xFC30181EUL, "fctiwz with reserved bit 11 set" },
	{ 0xFC28181EUL, "fctiwz with reserved bit 12 set" },
	{ 0xFC24181EUL, "fctiwz with reserved bit 13 set" },
	{ 0xFC22181EUL, "fctiwz with reserved bit 14 set" },
	{ 0xFC21181EUL, "fctiwz with reserved bit 15 set" },
	{ 0xFC30182CUL, "fsqrt with reserved bit 11 set" },
	{ 0xFC28182CUL, "fsqrt with reserved bit 12 set" },
	{ 0xFC24182CUL, "fsqrt with reserved bit 13 set" },
	{ 0xFC22182CUL, "fsqrt with reserved bit 14 set" },
	{ 0xFC21182CUL, "fsqrt with reserved bit 15 set" },
	{ 0xFC201C2CUL, "fsqrt with reserved bit 21 set" },
	{ 0xFC201A2CUL, "fsqrt with reserved bit 22 set" },
	{ 0xFC20192CUL, "fsqrt with reserved bit 23 set" },
	{ 0xFC2018ACUL, "fsqrt with reserved bit 24 set" },
	{ 0xFC20186CUL, "fsqrt with reserved bit 25 set" },
	{ 0xEC30182CUL, "fsqrts with reserved bit 11 set" },
	{ 0xEC28182CUL, "fsqrts with reserved bit 12 set" },
	{ 0xEC24182CUL, "fsqrts with reserved bit 13 set" },
	{ 0xEC22182CUL, "fsqrts with reserved bit 14 set" },
	{ 0xEC21182CUL, "fsqrts with reserved bit 15 set" },
	{ 0xEC201C2CUL, "fsqrts with reserved bit 21 set" },
	{ 0xEC201A2CUL, "fsqrts with reserved bit 22 set" },
	{ 0xEC20192CUL, "fsqrts with reserved bit 23 set" },
	{ 0xEC2018ACUL, "fsqrts with reserved bit 24 set" },
	{ 0xEC20186CUL, "fsqrts with reserved bit 25 set" },
	{ 0xEC301830UL, "fres with reserved bit 11 set" },
	{ 0xEC281830UL, "fres with reserved bit 12 set" },
	{ 0xEC241830UL, "fres with reserved bit 13 set" },
	{ 0xEC221830UL, "fres with reserved bit 14 set" },
	{ 0xEC211830UL, "fres with reserved bit 15 set" },
	{ 0xEC201C30UL, "fres with reserved bit 21 set" },
	{ 0xEC201A30UL, "fres with reserved bit 22 set" },
	{ 0xEC201930UL, "fres with reserved bit 23 set" },
	{ 0xEC2018B0UL, "fres with reserved bit 24 set" },
	{ 0xEC201870UL, "fres with reserved bit 25 set" },
	{ 0xFC301834UL, "frsqrte with reserved bit 11 set" },
	{ 0xFC281834UL, "frsqrte with reserved bit 12 set" },
	{ 0xFC241834UL, "frsqrte with reserved bit 13 set" },
	{ 0xFC221834UL, "frsqrte with reserved bit 14 set" },
	{ 0xFC211834UL, "frsqrte with reserved bit 15 set" },
	{ 0xFC201C34UL, "frsqrte with reserved bit 21 set" },
	{ 0xFC201A34UL, "frsqrte with reserved bit 22 set" },
	{ 0xFC201934UL, "frsqrte with reserved bit 23 set" },
	{ 0xFC2018B4UL, "frsqrte with reserved bit 24 set" },
	{ 0xFC201874UL, "frsqrte with reserved bit 25 set" },
	{ 0xFC2280F2UL, "fmul with reserved bit 16 set" },
	{ 0xFC2240F2UL, "fmul with reserved bit 17 set" },
	{ 0xFC2220F2UL, "fmul with reserved bit 18 set" },
	{ 0xFC2210F2UL, "fmul with reserved bit 19 set" },
	{ 0xFC2208F2UL, "fmul with reserved bit 20 set" },
	{ 0xEC2280F2UL, "fmuls with reserved bit 16 set" },
	{ 0xEC2240F2UL, "fmuls with reserved bit 17 set" },
	{ 0xEC2220F2UL, "fmuls with reserved bit 18 set" },
	{ 0xEC2210F2UL, "fmuls with reserved bit 19 set" },
	{ 0xEC2208F2UL, "fmuls with reserved bit 20 set" },
	{ 0xFC221C2AUL, "fadd with reserved bit 21 set" },
	{ 0xFC221A2AUL, "fadd with reserved bit 22 set" },
	{ 0xFC22192AUL, "fadd with reserved bit 23 set" },
	{ 0xFC2218AAUL, "fadd with reserved bit 24 set" },
	{ 0xFC22186AUL, "fadd with reserved bit 25 set" },
	{ 0xFC221C28UL, "fsub with reserved bit 21 set" },
	{ 0xFC221A28UL, "fsub with reserved bit 22 set" },
	{ 0xFC221928UL, "fsub with reserved bit 23 set" },
	{ 0xFC2218A8UL, "fsub with reserved bit 24 set" },
	{ 0xFC221868UL, "fsub with reserved bit 25 set" },
	{ 0xFC221C24UL, "fdiv with reserved bit 21 set" },
	{ 0xFC221A24UL, "fdiv with reserved bit 22 set" },
	{ 0xFC221924UL, "fdiv with reserved bit 23 set" },
	{ 0xFC2218A4UL, "fdiv with reserved bit 24 set" },
	{ 0xFC221864UL, "fdiv with reserved bit 25 set" },
	{ 0xEC221C2AUL, "fadds with reserved bit 21 set" },
	{ 0xEC221A2AUL, "fadds with reserved bit 22 set" },
	{ 0xEC22192AUL, "fadds with reserved bit 23 set" },
	{ 0xEC2218AAUL, "fadds with reserved bit 24 set" },
	{ 0xEC22186AUL, "fadds with reserved bit 25 set" },
	{ 0xEC221C28UL, "fsubs with reserved bit 21 set" },
	{ 0xEC221A28UL, "fsubs with reserved bit 22 set" },
	{ 0xEC221928UL, "fsubs with reserved bit 23 set" },
	{ 0xEC2218A8UL, "fsubs with reserved bit 24 set" },
	{ 0xEC221868UL, "fsubs with reserved bit 25 set" },
	{ 0xEC221C24UL, "fdivs with reserved bit 21 set" },
	{ 0xEC221A24UL, "fdivs with reserved bit 22 set" },
	{ 0xEC221924UL, "fdivs with reserved bit 23 set" },
	{ 0xEC2218A4UL, "fdivs with reserved bit 24 set" },
	{ 0xEC221864UL, "fdivs with reserved bit 25 set" },
	{ 0x7E0320ACUL, "dcbf with reserved bit 6 set" },
	{ 0x7D0320ACUL, "dcbf with reserved bit 7 set" },
	{ 0x7C8320ACUL, "dcbf with reserved bit 8 set" },
	{ 0x7C4320ACUL, "dcbf with reserved bit 9 set" },
	{ 0x7C2320ACUL, "dcbf with reserved bit 10 set" },
	{ 0x7E03206CUL, "dcbst with reserved bit 6 set" },
	{ 0x7D03206CUL, "dcbst with reserved bit 7 set" },
	{ 0x7C83206CUL, "dcbst with reserved bit 8 set" },
	{ 0x7C43206CUL, "dcbst with reserved bit 9 set" },
	{ 0x7C23206CUL, "dcbst with reserved bit 10 set" },
	{ 0x7E03222CUL, "dcbt with reserved bit 6 set" },
	{ 0x7D03222CUL, "dcbt with reserved bit 7 set" },
	{ 0x7C83222CUL, "dcbt with reserved bit 8 set" },
	{ 0x7C43222CUL, "dcbt with reserved bit 9 set" },
	{ 0x7C23222CUL, "dcbt with reserved bit 10 set" },
	{ 0x7E0321ECUL, "dcbtst with reserved bit 6 set" },
	{ 0x7D0321ECUL, "dcbtst with reserved bit 7 set" },
	{ 0x7C8321ECUL, "dcbtst with reserved bit 8 set" },
	{ 0x7C4321ECUL, "dcbtst with reserved bit 9 set" },
	{ 0x7C2321ECUL, "dcbtst with reserved bit 10 set" },
	{ 0x7E0327ECUL, "dcbz with reserved bit 6 set" },
	{ 0x7D0327ECUL, "dcbz with reserved bit 7 set" },
	{ 0x7C8327ECUL, "dcbz with reserved bit 8 set" },
	{ 0x7C4327ECUL, "dcbz with reserved bit 9 set" },
	{ 0x7C2327ECUL, "dcbz with reserved bit 10 set" },
	{ 0x7E0327ACUL, "icbi with reserved bit 6 set" },
	{ 0x7D0327ACUL, "icbi with reserved bit 7 set" },
	{ 0x7C8327ACUL, "icbi with reserved bit 8 set" },
	{ 0x7C4327ACUL, "icbi with reserved bit 9 set" },
	{ 0x7C2327ACUL, "icbi with reserved bit 10 set" },
	{ 0x7C642C96UL, "mulhw with reserved bit 21 set" },
	{ 0x7C642C16UL, "mulhwu with reserved bit 21 set" },
	{ 0x46000002UL, "sc with reserved bit 6 set" },
	{ 0x45000002UL, "sc with reserved bit 7 set" },
	{ 0x44800002UL, "sc with reserved bit 8 set" },
	{ 0x44400002UL, "sc with reserved bit 9 set" },
	{ 0x44200002UL, "sc with reserved bit 10 set" },
	{ 0x44100002UL, "sc with reserved bit 11 set" },
	{ 0x44080002UL, "sc with reserved bit 12 set" },
	{ 0x44040002UL, "sc with reserved bit 13 set" },
	{ 0x44020002UL, "sc with reserved bit 14 set" },
	{ 0x44010002UL, "sc with reserved bit 15 set" },
	{ 0x44008002UL, "sc with reserved bit 16 set" },
	{ 0x44004002UL, "sc with reserved bit 17 set" },
	{ 0x44002002UL, "sc with reserved bit 18 set" },
	{ 0x44001002UL, "sc with reserved bit 19 set" },
	{ 0x44000802UL, "sc with reserved bit 20 set" },
	{ 0x44000402UL, "sc with reserved bit 21 set" },
	{ 0x44000202UL, "sc with reserved bit 22 set" },
	{ 0x44000102UL, "sc with reserved bit 23 set" },
	{ 0x44000082UL, "sc with reserved bit 24 set" },
	{ 0x44000042UL, "sc with reserved bit 25 set" },
	{ 0x44000022UL, "sc with reserved bit 26 set" },
	{ 0x44000012UL, "sc with reserved bit 27 set" },
	{ 0x4400000AUL, "sc with reserved bit 28 set" },
	{ 0x44000006UL, "sc with reserved bit 29 set" },
	{ 0x44000003UL, "sc with reserved bit 31 set" },
	{ 0x7C642809UL, "tw with bit 31 set" },
	{ 0x7C832001UL, "cmpw with bit 31 set" },
	{ 0x7C6802A7UL, "mfspr with bit 31 set" },
	{ 0x7C6803A7UL, "mtspr with bit 31 set" },
	{ 0x7C6C42E7UL, "mftb with bit 31 set" },
	{ 0x7C6428AFUL, "lbzx with bit 31 set" },
	{ 0x7C642A2FUL, "lhzx with bit 31 set" },
	{ 0x7C642AAFUL, "lhax with bit 31 set" },
	{ 0x7C6429AFUL, "stbx with bit 31 set" },
	{ 0x7C642B2FUL, "sthx with bit 31 set" },
	{ 0x7C642C2DUL, "lwbrx with bit 31 set" },
	{ 0x7C642D2DUL, "stwbrx with bit 31 set" },
	{ 0x7C642C2FUL, "lfsx with bit 31 set" },
	{ 0x7C642CAFUL, "lfdx with bit 31 set" },
	{ 0x7C642D2FUL, "stfsx with bit 31 set" },
	{ 0x7C642DAFUL, "stfdx with bit 31 set" },
	{ 0x7C0320ADUL, "dcbf with bit 31 set" },
	{ 0x4C221A43UL, "creqv with bit 31 set" },
	{ 0x4C221A03UL, "crand with bit 31 set" },
	{ 0x4D140001UL, "mcrf with bit 31 set" },
	{ 0xFC821801UL, "fcmpu with bit 31 set" },
	{ 0xFD140081UL, "mcrfs with bit 31 set" },
	{ 0x7C600027UL, "mfcr with bit 31 set" },
	{ 0x7C642829UL, "lwarx with bit 31 set" },
	{ 0x7C0006ADUL, "eieio with bit 31 set" },
	{ 0x84600008UL, "lwzu with rA = 0" },
	{ 0x8C600008UL, "lbzu with rA = 0" },
	{ 0xA4600008UL, "lhzu with rA = 0" },
	{ 0xAC600008UL, "lhau with rA = 0" },
	{ 0x94600008UL, "stwu with rA = 0" },
	{ 0x9C600008UL, "stbu with rA = 0" },
	{ 0xB4600008UL, "sthu with rA = 0" },
	{ 0xC4600008UL, "lfsu with rA = 0" },
	{ 0xCC600008UL, "lfdu with rA = 0" },
	{ 0xD4600008UL, "stfsu with rA = 0" },
	{ 0xDC600008UL, "stfdu with rA = 0" },
	{ 0x84630008UL, "lwzu with rA = rD" },
	{ 0x8C630008UL, "lbzu with rA = rD" },
	{ 0xA4630008UL, "lhzu with rA = rD" },
	{ 0xAC630008UL, "lhau with rA = rD" },
	{ 0x7C60286EUL, "lwzux with rA = 0" },
	{ 0x7C6028EEUL, "lbzux with rA = 0" },
	{ 0x7C602A6EUL, "lhzux with rA = 0" },
	{ 0x7C602AEEUL, "lhaux with rA = 0" },
	{ 0x7C60296EUL, "stwux with rA = 0" },
	{ 0x7C6029EEUL, "stbux with rA = 0" },
	{ 0x7C602B6EUL, "sthux with rA = 0" },
	{ 0x7C602C6EUL, "lfsux with rA = 0" },
	{ 0x7C602CEEUL, "lfdux with rA = 0" },
	{ 0x7C602D6EUL, "stfsux with rA = 0" },
	{ 0x7C602DEEUL, "stfdux with rA = 0" },
	{ 0x7C63286EUL, "lwzux with rA = rD" },
	{ 0x7C6328EEUL, "lbzux with rA = rD" },
	{ 0x7C632A6EUL, "lhzux with rA = rD" },
	{ 0x7C632AEEUL, "lhaux with rA = rD" },
	{ 0xE8600009UL, "ldu with rA = 0" },
	{ 0xF8600009UL, "stdu with rA = 0" },
	{ 0xE8630009UL, "ldu with rA = rD" },
	{ 0x7C60286AUL, "ldux with rA = 0" },
	{ 0x7C63286AUL, "ldux with rA = rD" },
	{ 0x7C602AEAUL, "lwaux with rA = 0" },
	{ 0x7C632AEAUL, "lwaux with rA = rD" },
	{ 0x7C60296AUL, "stdux with rA = 0" },
	{ 0, NULL }
};

/* How many random instructions the round trip of each mode builds. */
#define ROUNDTRIP_CASES		200000UL

/* How many random words the byte round trip decodes in each mode. */
#define ROUNDTRIP_WORD_CASES	600000UL

/* How many forms the round trip builds at most. */
#define RT_FORM_MAX		1024

/* How many failures the round trip prints in full. */
#define RT_REPORT_LIMIT		12UL

/* How many distinct mnemonics the byte round trip tells apart at most. */
#define RT_NAME_MAX		512

/* The length of a mnemonic with its record dot, with the terminator. */
#define RT_NAME_SIZE		16

/*
 * What kind of operand a form takes at one place.
 *
 * Each kind is drawn at random within the range the manual gives the field.
 */
enum rt_kind {
	RTK_NONE,		/* no operand */
	RTK_R,			/* a general register, any of 0 to 31 */
	RTK_A,			/* a general register used as rA: r0 is drawn more often */
	RTK_F,			/* a floating-point register */
	RTK_CR,			/* a condition register field, written %crN */
	RTK_SI,			/* a signed 16-bit immediate */
	RTK_UI,			/* an unsigned 16-bit immediate */
	RTK_NSI,		/* the value of subi: the negative of a signed 16-bit immediate */
	RTK_U5,			/* a 5-bit number: shift, mask bound, BO, BI, TO, bit of the condition register */
	RTK_U6,			/* a 6-bit number: a doubleword shift or mask bound */
	RTK_U8,			/* an 8-bit mask: the CRM of mtcrf, the FM of mtfsf */
	RTK_SPR,		/* a special-purpose register number */
	RTK_L,			/* the L bit of a compare: 0, and 1 in the 64-bit mode */
	RTK_SYNCL,		/* the L field of sync: 0, and 1 in the 64-bit mode */
	RTK_MEM,		/* a displacement and a base register */
	RTK_MEMDS,		/* a displacement that is a multiple of 4 and a base register */
	RTK_REL14,		/* a conditional branch target: bytes from the instruction, a multiple of 4 */
	RTK_REL24,		/* an unconditional branch target */
	RTK_ABS14,		/* an absolute conditional branch target: a signed address, a multiple of 4 */
	RTK_ABS24		/* an absolute unconditional branch target */
};

/* Form flags. */
#define RTF_64		0x01U	/* the instruction exists only in the 64-bit architecture */
#define RTF_UPDATE_LOAD	0x02U	/* a load with update: rA is not r0 and not rD */
#define RTF_UPDATE_STORE 0x04U	/* a store with update: rA is not r0 */
#define RTF_CTR		0x08U	/* bcctr: the BO field does not decrement the count register */
#define RTF_EXTLWI	0x10U	/* extlwi: n in 1 to 32 and b in 0 to 32 - n */

/*
 * One form of instruction the round trip builds: a mnemonic as the assembler's
 * documentation lists it and the kind of each operand in the order written.
 */
struct rt_form {
	char mnemonic[RT_NAME_SIZE];
	unsigned flags;
	unsigned char kind[5];
};

/* The state of the generator that drives the round trips: a fixed seed, so a failure repeats. */
static uint32_t rt_state;

/* How many instructions were built, how many came back as another text or word, and how many the encoder refused. */
static unsigned long rt_cases;
static unsigned long rt_mismatches;
static unsigned long rt_refused;

/* The forms of the round trip of the mode being run: built from the instruction list of the manual and of the design of the encoder. */
static struct rt_form rt_forms[RT_FORM_MAX];
static unsigned rt_form_count;

/* The mode being run: 1 for the 64-bit mode. */
static int rt_mode64;

/* The assembler core's targets and operation tables for the round trip: copies of an existing target's description under other names and the hooks of the encoder in each mode. */
static struct zc_target rt_target_32;
static struct zc_target rt_target_64;
static struct as_target_ops rt_ops_32;
static struct as_target_ops rt_ops_64;

/* Where the assembler's messages go: a scratch file nobody reads. */
static FILE *rt_diagnostic_stream;

/* The primary opcodes the byte round trip draws from, so that every group of the opcode map is reached. */
static const unsigned char rt_primary_opcodes[] = {
	2, 3, 7, 8, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 23, 24, 25, 26, 27, 28, 29, 30,
	31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 48, 49, 50, 51, 52, 53, 54, 55,
	58, 59, 62, 63
};

/*
 * The instructions the decoder reads and the encoder does not write, by mnemonic (the record dot left off).  The compiler and the assembly sources of the tree use none of them; the decoder reads the rest of the opcode map of the manuals so that a word outside the compiler's set is still named.  The byte round trip passes a refusal of exactly these names and fails on any other.
 *
 * Values referenced: [PEM32] Appendix A Table A-2 and chapter 8, [PEM64] chapter 8 (the instructions).
 */
static const char *const decoder_only_names[] = {
	"lbzu", "lhzu", "lhau", "lwzu", "stbu", "sthu", "lfsu", "lfdu", "stfsu", "stfdu",
	"lbzux", "lhzux", "lhaux", "lwzux", "ldux", "lwaux", "stbux", "sthux", "stwux", "stdux",
	"lfsux", "lfdux", "stfsux", "stfdux", "lwax", "lwbrx", "lhbrx", "stwbrx", "sthbrx", "stfiwx",
	"addic.", "addme", "subfme", "addo", "addco", "addeo", "addmeo", "addzeo", "subfo", "subfco",
	"subfeo", "subfmeo", "subfzeo", "nego", "mullwo", "mulldo", "divwo", "divwuo", "divdo", "divduo",
	"eqv", "orc", "nand", "cntlzw", "cntlzd", "rlwnm", "rldcl", "rldcr", "rldimi", "td",
	"tdi", "crand", "crandc", "crnand", "crorc", "mcrf", "mcrfs", "mcrxr", "mtfsb0", "mtfsb1",
	"mtfsfi", "eieio", "dcbf", "dcbst", "dcbt", "dcbtst", "dcbz", "icbi", "fmadds", "fmsubs",
	"fnmadd", "fnmsub", "fnmadds", "fnmsubs", "fsel", "fsqrt", "fsqrts", "fres", "frsqrte", "fctiw",
	"fctid", "fnabs", "mftb", "mftbu"
};

/* Forward declarations. */
static void check_vector(const struct dec_vector *vector);
static void check_simplified(const struct simplified_vector *vector);
static void check_refused(const struct refused_word *word);
static void check_text_shape(uint32_t word, const char *text);
static uint32_t next_random(uint32_t *state);
static void test_dec_table(void);
static void test_dec_simplified(void);
static void test_dec_mode(void);
static void test_dec_refusals(void);
static void test_dec_buffer(void);
static void test_dec_random_words(void);
static void test_roundtrip_random_64(void);
static void test_roundtrip_random_32(void);
static void test_roundtrip_words(void);
static void make_roundtrip_ops(void);
static int assemble_word(int mode64, const char *text, uint32_t *word);
static uint32_t rt_next(void);
static uint32_t rt_below(uint32_t limit);
static int64_t rt_range(int64_t minimum, int64_t maximum);
static struct ppc_asm_operand rt_register(enum ppc_operand_kind kind, unsigned number);
static struct ppc_asm_operand rt_constant(int64_t value);
static struct ppc_asm_operand rt_memory(int64_t displacement, unsigned base);
static unsigned rt_base_register(void);
static struct ppc_asm_operand rt_operand(unsigned kind);
static void add_form(const char *mnemonic, unsigned flags, unsigned kind0, unsigned kind1, unsigned kind2, unsigned kind3, unsigned kind4);
static void add_record_form(const char *mnemonic, unsigned flags, unsigned kind0, unsigned kind1, unsigned kind2, unsigned kind3, unsigned kind4);
static void build_forms(void);
static void adjust_operands(const struct rt_form *form, struct ppc_asm_inst *inst);
static void report_roundtrip(const char *what, const char *text, uint32_t word, const char *other);
static void run_roundtrip_case(const struct rt_form *form);
static void run_roundtrip_random(int mode64, uint32_t seed);
static int is_decoder_only(const char *text);
static void note_mnemonic(const char *text, char names[][RT_NAME_SIZE], unsigned *count);
static uint32_t rt_random_word(void);
static void run_random_roundtrip_words(int mode64, uint32_t seed);

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_dec_table();
	test_dec_simplified();
	test_dec_mode();
	test_dec_refusals();
	test_dec_buffer();
	test_dec_random_words();
	test_roundtrip_random_64();
	test_roundtrip_random_32();
	test_roundtrip_words();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ppc_dec");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

/*
 * Checks one worked vector in both modes.
 */
static void
check_vector(
	const struct dec_vector *vector)
{
	char text[TEXT_SIZE];
	unsigned long failures_before;
	int status;

	/* The 64-bit mode decodes every vector to its text. */
	failures_before = check_failures;
	status = ppcdec_decode(vector->word, 1, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, vector->text);

	/* The 32-bit mode decodes a shared vector to the same text and refuses a 64-bit-only one. */
	status = ppcdec_decode(vector->word, 0, text, sizeof(text));
	if (vector->modes == DEC_BOTH) {
		CHECK_I64(status, 0);
		CHECK_STR(text, vector->text);
	} else {
		CHECK_I64(status, -1);
		CHECK_STR(text, "");
	}

	/* Names the vector when a check failed. */
	if (check_failures != failures_before)
		printf("  word 0x%08lx: %s\n", (unsigned long)vector->word, vector->derivation);
}

/*
 * Checks one boundary of a simplified mnemonic in both modes.
 */
static void
check_simplified(
	const struct simplified_vector *vector)
{
	char text[TEXT_SIZE];
	unsigned long failures_before;
	int status;

	/* The 64-bit mode. */
	failures_before = check_failures;
	status = ppcdec_decode(vector->word, 1, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, vector->text64);

	/* The 32-bit mode: the same word, another text, or a refusal. */
	status = ppcdec_decode(vector->word, 0, text, sizeof(text));
	if (vector->text32 == NULL) {
		CHECK_I64(status, -1);
		CHECK_STR(text, "");
	} else {
		CHECK_I64(status, 0);
		CHECK_STR(text, vector->text32);
	}

	/* Names the vector when a check failed. */
	if (check_failures != failures_before)
		printf("  word 0x%08lx: %s\n", (unsigned long)vector->word, vector->derivation);
}

/*
 * Checks that a word is refused in both modes and leaves an empty string.
 */
static void
check_refused(
	const struct refused_word *word)
{
	char text[TEXT_SIZE];
	unsigned long failures_before;
	int status;

	/* Starts from a non-empty string so that an untouched buffer shows. */
	failures_before = check_failures;
	strcpy(text, "x");
	status = ppcdec_decode(word->word, 1, text, sizeof(text));
	CHECK_I64(status, -1);
	CHECK_STR(text, "");
	strcpy(text, "x");
	status = ppcdec_decode(word->word, 0, text, sizeof(text));
	CHECK_I64(status, -1);
	CHECK_STR(text, "");

	/* Names the word when a check failed. */
	if (check_failures != failures_before)
		printf("  word 0x%08lx must be refused: %s\n", (unsigned long)word->word, word->reason);
}

/*
 * Checks the shape every decoded text must have: a lowercase mnemonic, then
 * optionally a tab and operands separated by ", ", written with the characters
 * of the canonical syntax only.
 */
static void
check_text_shape(
	uint32_t word,
	const char *text)
{
	size_t index;
	size_t length;
	unsigned tabs;
	char character;

	/* The text is not empty and starts with a lowercase letter. */
	length = strlen(text);
	if (length == 0) {
		check_fail(__FILE__, __LINE__, "decoded text is empty");
		printf("  word 0x%08lx\n", (unsigned long)word);
		return;
	}
	if (text[0] < 'a' || text[0] > 'z') {
		check_fail(__FILE__, __LINE__, "decoded text does not start with a lowercase letter");
		printf("  word 0x%08lx: \"%s\"\n", (unsigned long)word, text);
		return;
	}

	/* Every character belongs to the canonical syntax, and there is at most one tab. */
	tabs = 0;
	for (index = 0;
	     index < length;
	     index++) {
		character = text[index];
		if (character == '\t') {
			tabs++;
			continue;
		}
		if (character >= 'a' && character <= 'z')
			continue;
		if (character >= '0' && character <= '9')
			continue;
		if (character == '.' || character == '%' || character == '+' ||
		    character == '-' || character == '(' || character == ')' ||
		    character == ',' || character == ' ')
			continue;
		check_fail(__FILE__, __LINE__, "decoded text has a character outside the syntax");
		printf("  word 0x%08lx: \"%s\"\n", (unsigned long)word, text);
		return;
	}
	if (tabs > 1) {
		check_fail(__FILE__, __LINE__, "decoded text has more than one tab");
		printf("  word 0x%08lx: \"%s\"\n", (unsigned long)word, text);
		return;
	}

	/* A text with operands has its tab right after the mnemonic, and none ends with a separator or a space. */
	if (text[length - 1] == ' ' || text[length - 1] == ',' || text[length - 1] == '\t') {
		check_fail(__FILE__, __LINE__, "decoded text ends with a separator");
		printf("  word 0x%08lx: \"%s\"\n", (unsigned long)word, text);
		return;
	}
	if (tabs == 0 && strchr(text, ' ') != NULL) {
		check_fail(__FILE__, __LINE__, "decoded text has operands without a tab");
		printf("  word 0x%08lx: \"%s\"\n", (unsigned long)word, text);
		return;
	}
	CHECK(1);
}

/*
 * Steps a 32-bit xorshift generator, so the random words are the same in every run.
 */
static uint32_t
next_random(
	uint32_t *state)
{
	uint32_t value;

	/* One round of xorshift32. */
	value = *state;
	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	*state = value;

	/* The new value. */
	return value;
}

/*
 * Checks every worked vector, the instructions of the 64-bit architecture
 * first as the table is ordered.
 */
static void
test_dec_table(void)
{
	size_t index;

	/* Decodes each row in both modes. */
	for (index = 0;
	     dec_vectors[index].text != NULL;
	     index++)
		check_vector(&dec_vectors[index]);

	/* The table must keep at least the rows it was written with. */
	CHECK(index >= VECTOR_MINIMUM);
}

/*
 * Checks the boundaries of every simplified mnemonic.
 */
static void
test_dec_simplified(void)
{
	size_t index;

	/* Decodes each boundary in both modes. */
	for (index = 0;
	     simplified_vectors[index].text64 != NULL;
	     index++)
		check_simplified(&simplified_vectors[index]);

	/* The table must keep the boundaries it was written with. */
	CHECK(index >= 100);
}

/*
 * Checks that every instruction of the 64-bit architecture is refused in the
 * 32-bit mode and accepted in the 64-bit mode.
 */
static void
test_dec_mode(void)
{
	char text[TEXT_SIZE];
	size_t index;
	size_t name_index;
	size_t length;
	unsigned found;
	unsigned long only64;
	int status;

	/* Decodes every 64-bit-only vector in both modes, counting them. */
	only64 = 0;
	for (index = 0;
	     dec_vectors[index].text != NULL;
	     index++) {
		if (dec_vectors[index].modes != DEC_64ONLY)
			continue;
		only64++;
		status = ppcdec_decode(dec_vectors[index].word, 1, text, sizeof(text));
		CHECK_I64(status, 0);
		status = ppcdec_decode(dec_vectors[index].word, 0, text, sizeof(text));
		CHECK_I64(status, -1);
	}
	CHECK(only64 >= 100);

	/* Every mnemonic of the 64-bit architecture appears in some 64-bit-only vector. */
	for (name_index = 0;
	     sixty_four_bit_names[name_index] != NULL;
	     name_index++) {
		found = 0;
		for (index = 0;
		     dec_vectors[index].text != NULL;
		     index++) {
			if (dec_vectors[index].modes != DEC_64ONLY)
				continue;
			length = strlen(sixty_four_bit_names[name_index]);
			if (strncmp(dec_vectors[index].text, sixty_four_bit_names[name_index], length) != 0)
				continue;
			if (dec_vectors[index].text[length] != '\0' &&
			    dec_vectors[index].text[length] != '\t')
				continue;
			found = 1;
			break;
		}
		if (!found) {
			check_fail(__FILE__, __LINE__, "a mnemonic of the 64-bit architecture has no vector");
			printf("  %s\n", sixty_four_bit_names[name_index]);
		} else {
			CHECK(1);
		}
	}

	/* The compare with the L bit set and the instruction sync with L = 1 are 64-bit only; the compare with L = 0 is not. */
	status = ppcdec_decode(0x2C230000UL, 0, text, sizeof(text));
	CHECK_I64(status, -1);
	status = ppcdec_decode(0x2C030000UL, 0, text, sizeof(text));
	CHECK_I64(status, 0);
	status = ppcdec_decode(0x7C2004ACUL, 0, text, sizeof(text));
	CHECK_I64(status, -1);
	status = ppcdec_decode(0x7C2004ACUL, 1, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, "lwsync");
}

/*
 * Checks the refusals.
 */
static void
test_dec_refusals(void)
{
	size_t index;

	/* Decodes each refused word in both modes. */
	for (index = 0;
	     refused_words[index].reason != NULL;
	     index++)
		check_refused(&refused_words[index]);

	/* The table must keep at least the refusals it was written with. */
	CHECK(index >= 100);
}

/*
 * Checks every output buffer size from empty to one byte too small.
 */
static void
test_dec_buffer(void)
{
	char text[TEXT_SIZE];
	char guard[TEXT_SIZE];
	size_t size;
	size_t length;
	int status;

	/* The text of lwz %r3, 8(%r4) is 15 characters and needs 16 bytes with its terminator. */
	length = strlen("lwz\t%r3, 8(%r4)");
	for (size = 0;
	     size <= length;
	     size++) {
		memset(guard, 'z', sizeof(guard));
		status = ppcdec_decode(0x80640008UL, 1, guard, size);
		CHECK_I64(status, -1);
		if (size > 0)
			CHECK(guard[0] == '\0');
		if (size < sizeof(guard))
			CHECK(guard[size] == 'z');
	}

	/* The exact size succeeds, and nothing is written past it. */
	memset(guard, 'z', sizeof(guard));
	status = ppcdec_decode(0x80640008UL, 1, guard, length + 1);
	CHECK_I64(status, 0);
	CHECK_STR(guard, "lwz\t%r3, 8(%r4)");
	CHECK(guard[length + 1] == 'z');

	/* A long text (a conditional branch with a CR field) in a buffer one byte short is refused. */
	status = ppcdec_decode(0x41860008UL, 1, text, sizeof(text));
	CHECK_I64(status, 0);
	CHECK_STR(text, "beq\t%cr1, .+8");
	length = strlen(text);
	status = ppcdec_decode(0x41860008UL, 1, text, length);
	CHECK_I64(status, -1);
	status = ppcdec_decode(0x41860008UL, 1, text, length + 1);
	CHECK_I64(status, 0);
}

/*
 * Decodes a million random words in each mode, with some of the reserved
 * bits cleared so that a useful share decodes.
 */
static void
test_dec_random_words(void)
{
	char text32[TEXT_SIZE];
	char text64[TEXT_SIZE];
	uint32_t state;
	uint32_t word;
	uint32_t choice;
	unsigned long count;
	unsigned long accepted32;
	unsigned long accepted64;
	int status32;
	int status64;

	/* Walks a fixed sequence of words. */
	state = 0x2545F491UL;
	accepted32 = 0;
	accepted64 = 0;
	for (count = 0;
	     count < RANDOM_WORDS;
	     count++) {
		word = next_random(&state);

		/* Half the words keep the fields as drawn; the others clear the groups of bits that are reserved in many layouts. */
		choice = next_random(&state);
		if ((choice & 1U) != 0)
			word &= ~(uint32_t)0x00000001UL;
		if ((choice & 2U) != 0)
			word &= ~(uint32_t)0x0000F800UL;
		if ((choice & 4U) != 0)
			word &= ~(uint32_t)0x001F0000UL;
		if ((choice & 8U) != 0)
			word &= ~(uint32_t)0x03E00000UL;
		if ((choice & 16U) != 0)
			word &= ~(uint32_t)0x000007C0UL;

		/* Decodes in both modes. */
		status32 = ppcdec_decode(word, 0, text32, sizeof(text32));
		status64 = ppcdec_decode(word, 1, text64, sizeof(text64));

		/* A refusal leaves an empty string; an acceptance has the shape of the syntax. */
		if (status64 == 0) {
			accepted64++;
			check_text_shape(word, text64);
		} else {
			CHECK_I64(status64, -1);
			CHECK(text64[0] == '\0');
		}
		if (status32 == 0) {
			accepted32++;
			check_text_shape(word, text32);
		} else {
			CHECK_I64(status32, -1);
			CHECK(text32[0] == '\0');
		}

		/* The 32-bit mode never accepts what the 64-bit mode refuses, and both give the same text. */
		if (status32 == 0) {
			CHECK_I64(status64, 0);
			if (status64 == 0)
				CHECK_STR(text32, text64);
		}
	}

	/* Enough words decoded for the run to mean something, and the 64-bit mode accepts more. */
	CHECK(accepted64 >= accepted32);
	CHECK(accepted32 >= 50000UL);
	printf("random words: %lu words, %lu decoded in the 32-bit mode, %lu in the 64-bit mode\n",
	       count, accepted32, accepted64);
}

/*
 * Fills the targets and the operation tables the assembler core is given in the round trips.
 */
static void
make_roundtrip_ops(void)
{
	/* The targets are an existing one's description under other names; no line of the round trip depends on its fields. */
	memcpy(&rt_target_32, &zc_target_x86_64, sizeof(rt_target_32));
	rt_target_32.name = "ppc32-test";
	memcpy(&rt_target_64, &zc_target_x86_64, sizeof(rt_target_64));
	rt_target_64.name = "ppc64-test";

	/* The 32-bit operation table is the hooks of the encoder with the 32-bit mode's instruction and data hooks. */
	rt_ops_32.target = &rt_target_32;
	rt_ops_32.comment_chars = "#";
	rt_ops_32.instruction = p32_as_instruction;
	rt_ops_32.apply_fixup = ppc_as_apply_fixup;
	rt_ops_32.modifier = ppc_as_modifier;
	rt_ops_32.directive = ppc_as_directive;
	rt_ops_32.data_reloc = p32_as_data_reloc;
	rt_ops_32.fill_code = ppc_as_fill_code;

	/* The 64-bit table differs in the two hooks that depend on the mode. */
	rt_ops_64 = rt_ops_32;
	rt_ops_64.target = &rt_target_64;
	rt_ops_64.instruction = p64_as_instruction;
	rt_ops_64.data_reloc = p64_as_data_reloc;

	/* The messages of refused texts go to a scratch file. */
	rt_diagnostic_stream = tmpfile();
	if (rt_diagnostic_stream == NULL) {
		fprintf(stderr, "cannot open a scratch file\n");
		exit(2);
	}
}

/*
 * Assembles one statement and returns its word: 0, or -1 when the assembler refused it, left a relocation, or did not give exactly four bytes.
 */
static int
assemble_word(
	int mode64,
	const char *text,
	uint32_t *word)
{
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_target *target;
	const struct as_target_ops *ops;
	const struct zc_obj_section *section;
	const unsigned char *data;
	uint32_t index;
	int status;

	/* Takes the target and the operation table of the mode. */
	target = &rt_target_32;
	ops = &rt_ops_32;
	if (mode64) {
		target = &rt_target_64;
		ops = &rt_ops_64;
	}

	/* Starts a fresh diagnostic sink and an empty object for the text. */
	zc_diag_init(&diag, "test_ppc_dec", rt_diagnostic_stream);
	zc_obj_init(&obj, target);

	/* Assembles the text. */
	status = as_assemble_ops("test.s", text, strlen(text), target, ops, &obj, &diag);
	if (status != 0 || diag.error_count != 0) {
		zc_obj_free(&obj);
		return -1;
	}

	/* The instruction is in .text, is one word, and leaves nothing to relocate. */
	index = zc_obj_find_section(&obj, ".text");
	section = zc_obj_section_at(&obj, index);
	if (section->relocs.count != 0 || section->data.length != 4) {
		zc_obj_free(&obj);
		return -1;
	}

	/* The word is big endian. */
	data = section->data.data;
	*word = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) | ((uint32_t)data[2] << 8) | (uint32_t)data[3];
	zc_obj_free(&obj);

	/* Succeeded: the word is the encoding. */
	return 0;
}

/*
 * Returns the next number of the generator (a xorshift step; the state is never zero).
 */
static uint32_t
rt_next(void)
{
	uint32_t value;

	/* One round of xorshift32. */
	value = rt_state;
	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	rt_state = value;

	/* The new value. */
	return value;
}

/*
 * Returns a number below limit.
 */
static uint32_t
rt_below(
	uint32_t limit)
{
	/* The high bits are the better ones. */
	return (rt_next() >> 8) % limit;
}

/*
 * Returns a number from minimum to maximum: one time in four an end of the range or a value next to zero, otherwise a uniform draw.
 */
static int64_t
rt_range(
	int64_t minimum,
	int64_t maximum)
{
	uint32_t draw;
	int64_t value;

	/* The ends and the small values are where the encodings break. */
	draw = rt_below(16);
	if (draw == 0)
		return minimum;
	if (draw == 1)
		return maximum;
	if (draw == 2 || draw == 3) {
		value = (int64_t)draw - 2;
		if (value < minimum)
			value = minimum;
		if (value > maximum)
			value = maximum;
		return value;
	}

	/* Otherwise uniform over the range. */
	return minimum + (int64_t)rt_below((uint32_t)(maximum - minimum + 1));
}

/*
 * Returns a register operand of a kind (general, floating-point or a condition register field) and a number.
 */
static struct ppc_asm_operand
rt_register(
	enum ppc_operand_kind kind,
	unsigned number)
{
	struct ppc_asm_operand operand;

	/* A register has a number and nothing else. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = kind;
	operand.number = number;

	/* The operand. */
	return operand;
}

/*
 * Returns a constant operand.
 */
static struct ppc_asm_operand
rt_constant(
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
 * Returns a memory operand with a constant displacement.
 */
static struct ppc_asm_operand
rt_memory(
	int64_t displacement,
	unsigned base)
{
	struct ppc_asm_operand operand;

	/* The displacement is the expression of the operand. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = PPC_OPD_MEM;
	operand.expr.is_constant = 1;
	operand.expr.value = displacement;
	operand.base = base;

	/* The operand. */
	return operand;
}

/*
 * Returns a register number for rA: r0 one time in six, since it reads as the value zero in the forms that take a base.
 */
static unsigned
rt_base_register(void)
{
	/* r0 is the register with the special meaning. */
	if (rt_below(6) == 0)
		return 0;

	/* Any other. */
	return rt_below(32);
}

/*
 * Returns an operand of a kind with a random value in the range the manual gives the field.
 */
static struct ppc_asm_operand
rt_operand(
	unsigned kind)
{
	struct ppc_asm_operand operand;
	int64_t value;

	/* Chooses the range by the kind. */
	switch (kind) {
	case RTK_R:
		return rt_register(PPC_OPD_GPR, rt_below(32));
	case RTK_A:
		return rt_register(PPC_OPD_GPR, rt_base_register());
	case RTK_F:
		return rt_register(PPC_OPD_FPR, rt_below(32));
	case RTK_CR:
		return rt_register(PPC_OPD_CR, rt_below(8));
	case RTK_SI:
		return rt_constant(rt_range(-32768, 32767));
	case RTK_UI:
		return rt_constant(rt_range(0, 65535));
	case RTK_NSI:
		return rt_constant(rt_range(-32767, 32768));
	case RTK_U5:
		return rt_constant((int64_t)rt_below(32));
	case RTK_U6:
		return rt_constant((int64_t)rt_below(64));
	case RTK_U8:
		return rt_constant(rt_range(0, 255));
	case RTK_SPR:
		/* The registers that have a name of their own are drawn often. */
		if (rt_below(2) == 0) {
			value = 1;
			if (rt_below(2) == 0)
				value = 8 + (int64_t)rt_below(2);
			return rt_constant(value);
		}
		return rt_constant(rt_range(0, 1023));
	case RTK_L:
	case RTK_SYNCL:
		/* The 32-bit architecture has no doubleword compare and no lightweight sync. */
		value = 0;
		if (rt_mode64)
			value = (int64_t)rt_below(2);
		return rt_constant(value);
	case RTK_MEM:
		return rt_memory(rt_range(-32768, 32767), rt_base_register());
	case RTK_MEMDS:
		return rt_memory(4 * rt_range(-8192, 8191), rt_base_register());
	case RTK_REL14:
		return rt_constant(4 * rt_range(-8192, 8191));
	case RTK_REL24:
		return rt_constant(4 * rt_range(-8388608, 8388607));
	case RTK_ABS14:
		return rt_constant(4 * rt_range(-8192, 8191));
	case RTK_ABS24:
		return rt_constant(4 * rt_range(-8388608, 8388607));
	default:
		break;
	}

	/* No operand. */
	memset(&operand, 0, sizeof(operand));
	return operand;
}

/*
 * Adds one form to the table of the round trip, unless the mode does not have the instruction.
 */
static void
add_form(
	const char *mnemonic,
	unsigned flags,
	unsigned kind0,
	unsigned kind1,
	unsigned kind2,
	unsigned kind3,
	unsigned kind4)
{
	struct rt_form *form;

	/* The instructions of the 64-bit architecture are not built in the 32-bit mode. */
	if ((flags & RTF_64) != 0 && !rt_mode64)
		return;

	/* The table is a fixed size. */
	if (rt_form_count >= RT_FORM_MAX) {
		fprintf(stderr, "too many round-trip forms\n");
		exit(2);
	}
	form = &rt_forms[rt_form_count];
	rt_form_count++;

	/* The mnemonic, the flags and the kinds. */
	strcpy(form->mnemonic, mnemonic);
	form->flags = flags;
	form->kind[0] = (unsigned char)kind0;
	form->kind[1] = (unsigned char)kind1;
	form->kind[2] = (unsigned char)kind2;
	form->kind[3] = (unsigned char)kind3;
	form->kind[4] = (unsigned char)kind4;
}

/*
 * Adds a form and the same form with the record bit, written with a dot after the mnemonic.
 */
static void
add_record_form(
	const char *mnemonic,
	unsigned flags,
	unsigned kind0,
	unsigned kind1,
	unsigned kind2,
	unsigned kind3,
	unsigned kind4)
{
	char dotted[RT_NAME_SIZE];

	/* Without and with the dot. */
	add_form(mnemonic, flags, kind0, kind1, kind2, kind3, kind4);
	strcpy(dotted, mnemonic);
	strcat(dotted, ".");
	add_form(dotted, flags, kind0, kind1, kind2, kind3, kind4);
}

/*
 * Builds the forms of the round trip in the mode being run, from the instruction list of the encoder's documentation and the operand order of each instruction's page of the manual.
 *
 * Values referenced: [PEM32] chapter 8 (the operands of each instruction in the order the assembler syntax gives them) and Appendix F (the extended mnemonics), [PEM64] chapter 8.
 */
static void
build_forms(void)
{
	static const char *const arith3[] = {
		"add", "addc", "adde", "subf", "subfc", "subfe", "mullw", "mulhw", "mulhwu", "divw", "divwu"
	};
	static const char *const arith3_64[] = { "mulld", "mulhd", "mulhdu", "divd", "divdu" };
	static const char *const arith2[] = { "addze", "subfze", "neg" };
	static const char *const logical3[] = { "and", "andc", "or", "xor", "nor", "slw", "srw", "sraw" };
	static const char *const logical3_64[] = { "sld", "srd", "srad" };
	static const char *const extend2[] = { "extsb", "extsh" };
	static const char *const immediate_signed[] = { "addi", "addis", "addic", "subfic", "mulli" };
	static const char *const immediate_logical[] = { "andi.", "andis.", "ori", "oris", "xori", "xoris" };
	static const char *const memory_integer[] = { "lbz", "lhz", "lha", "lwz", "stb", "sth", "stw" };
	static const char *const memory_float[] = { "lfs", "lfd", "stfs", "stfd" };
	static const char *const indexed_integer[] = { "lbzx", "lhzx", "lhax", "lwzx", "stbx", "sthx", "stwx", "lwarx", "stwcx." };
	static const char *const indexed_integer_64[] = { "ldx", "stdx", "ldarx", "stdcx." };
	static const char *const indexed_float[] = { "lfsx", "lfdx", "stfsx", "stfdx" };
	static const char *const float3[] = { "fadd", "fadds", "fsub", "fsubs", "fdiv", "fdivs" };
	static const char *const float_c[] = { "fmul", "fmuls" };
	static const char *const float4[] = { "fmadd", "fmsub" };
	static const char *const float2[] = { "fneg", "fabs", "fmr", "frsp", "fctiwz" };
	static const char *const float2_64[] = { "fctidz", "fcfid" };
	static const char *const cr_logical[] = { "creqv", "crxor", "crnor", "cror" };
	static const char *const compare_names[] = { "cmpw", "cmplw" };
	static const char *const compare_immediate[] = { "cmpwi", "cmplwi" };
	static const char *const compare_names_64[] = { "cmpd", "cmpld" };
	static const char *const compare_immediate_64[] = { "cmpdi", "cmpldi" };
	static const char *const conditions[8] = { "blt", "bgt", "beq", "bun", "bge", "ble", "bne", "bnu" };
	static const char *const named_register[] = { "mflr", "mfctr", "mfxer" };
	static const char *const named_register_to[] = { "mtlr", "mtctr", "mtxer" };
	static const char *const shift_names[] = { "slwi", "srwi", "clrlwi", "clrrwi", "rotlwi" };
	static const char *const shift_names_64[] = { "sldi", "srdi", "clrldi", "clrrdi" };
	char name[RT_NAME_SIZE];
	unsigned index;

	/* Starts empty. */
	rt_form_count = 0;

	/* The XO and X forms with three registers, then two, each with and without the record bit. */
	for (index = 0;
	     index < ZC_COUNTOF(arith3);
	     index++)
		add_record_form(arith3[index], 0, RTK_R, RTK_R, RTK_R, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(arith3_64);
	     index++)
		add_record_form(arith3_64[index], RTF_64, RTK_R, RTK_R, RTK_R, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(arith2);
	     index++)
		add_record_form(arith2[index], 0, RTK_R, RTK_R, RTK_NONE, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(logical3);
	     index++)
		add_record_form(logical3[index], 0, RTK_R, RTK_R, RTK_R, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(logical3_64);
	     index++)
		add_record_form(logical3_64[index], RTF_64, RTK_R, RTK_R, RTK_R, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(extend2);
	     index++)
		add_record_form(extend2[index], 0, RTK_R, RTK_R, RTK_NONE, RTK_NONE, RTK_NONE);
	add_record_form("extsw", RTF_64, RTK_R, RTK_R, RTK_NONE, RTK_NONE, RTK_NONE);
	add_record_form("srawi", 0, RTK_R, RTK_R, RTK_U5, RTK_NONE, RTK_NONE);
	add_record_form("sradi", RTF_64, RTK_R, RTK_R, RTK_U6, RTK_NONE, RTK_NONE);

	/* The rotates. */
	add_record_form("rlwinm", 0, RTK_R, RTK_R, RTK_U5, RTK_U5, RTK_U5);
	add_record_form("rlwimi", 0, RTK_R, RTK_R, RTK_U5, RTK_U5, RTK_U5);
	add_record_form("rldicl", RTF_64, RTK_R, RTK_R, RTK_U6, RTK_U6, RTK_NONE);
	add_record_form("rldicr", RTF_64, RTK_R, RTK_R, RTK_U6, RTK_U6, RTK_NONE);
	add_record_form("rldic", RTF_64, RTK_R, RTK_R, RTK_U6, RTK_U6, RTK_NONE);

	/* The D forms with an immediate. */
	for (index = 0;
	     index < ZC_COUNTOF(immediate_signed);
	     index++)
		add_form(immediate_signed[index], 0, RTK_R, RTK_A, RTK_SI, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(immediate_logical);
	     index++)
		add_form(immediate_logical[index], 0, RTK_R, RTK_R, RTK_UI, RTK_NONE, RTK_NONE);
	add_form("cmpi", 0, RTK_CR, RTK_L, RTK_R, RTK_SI, RTK_NONE);
	add_form("cmpli", 0, RTK_CR, RTK_L, RTK_R, RTK_UI, RTK_NONE);
	add_form("cmp", 0, RTK_CR, RTK_L, RTK_R, RTK_R, RTK_NONE);
	add_form("cmpl", 0, RTK_CR, RTK_L, RTK_R, RTK_R, RTK_NONE);

	/* The loads and stores: displacement and base, the update store, the doubleword forms, and the indexed forms. */
	for (index = 0;
	     index < ZC_COUNTOF(memory_integer);
	     index++)
		add_form(memory_integer[index], 0, RTK_R, RTK_MEM, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("stwu", RTF_UPDATE_STORE, RTK_R, RTK_MEM, RTK_NONE, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(memory_float);
	     index++)
		add_form(memory_float[index], 0, RTK_F, RTK_MEM, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("ld", RTF_64, RTK_R, RTK_MEMDS, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("lwa", RTF_64, RTK_R, RTK_MEMDS, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("std", RTF_64, RTK_R, RTK_MEMDS, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("ldu", RTF_64 | RTF_UPDATE_LOAD, RTK_R, RTK_MEMDS, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("stdu", RTF_64 | RTF_UPDATE_STORE, RTK_R, RTK_MEMDS, RTK_NONE, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(indexed_integer);
	     index++)
		add_form(indexed_integer[index], 0, RTK_R, RTK_R, RTK_R, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(indexed_integer_64);
	     index++)
		add_form(indexed_integer_64[index], RTF_64, RTK_R, RTK_R, RTK_R, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(indexed_float);
	     index++)
		add_form(indexed_float[index], 0, RTK_F, RTK_R, RTK_R, RTK_NONE, RTK_NONE);

	/* The condition register, the special registers, the barriers and the system call. */
	add_form("mfcr", 0, RTK_R, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("mtcrf", 0, RTK_U8, RTK_R, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("mfspr", 0, RTK_R, RTK_SPR, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("mtspr", 0, RTK_SPR, RTK_R, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("sync", 0, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("sync", 0, RTK_SYNCL, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("lwsync", RTF_64, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("isync", 0, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("sc", 0, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(cr_logical);
	     index++)
		add_form(cr_logical[index], 0, RTK_U5, RTK_U5, RTK_U5, RTK_NONE, RTK_NONE);
	add_form("tw", 0, RTK_U5, RTK_R, RTK_R, RTK_NONE, RTK_NONE);
	add_form("twi", 0, RTK_U5, RTK_R, RTK_SI, RTK_NONE, RTK_NONE);

	/* The branches: relative and absolute, with and without link, and to a register. */
	add_form("b", 0, RTK_REL24, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("bl", 0, RTK_REL24, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("ba", 0, RTK_ABS24, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("bla", 0, RTK_ABS24, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("bc", 0, RTK_U5, RTK_U5, RTK_REL14, RTK_NONE, RTK_NONE);
	add_form("bcl", 0, RTK_U5, RTK_U5, RTK_REL14, RTK_NONE, RTK_NONE);
	add_form("bca", 0, RTK_U5, RTK_U5, RTK_ABS14, RTK_NONE, RTK_NONE);
	add_form("bcla", 0, RTK_U5, RTK_U5, RTK_ABS14, RTK_NONE, RTK_NONE);
	add_form("bclr", 0, RTK_U5, RTK_U5, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("bclrl", 0, RTK_U5, RTK_U5, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("bcctr", RTF_CTR, RTK_U5, RTK_U5, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("bcctrl", RTF_CTR, RTK_U5, RTK_U5, RTK_NONE, RTK_NONE, RTK_NONE);

	/* The floating-point instructions. */
	for (index = 0;
	     index < ZC_COUNTOF(float3);
	     index++)
		add_record_form(float3[index], 0, RTK_F, RTK_F, RTK_F, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(float_c);
	     index++)
		add_record_form(float_c[index], 0, RTK_F, RTK_F, RTK_F, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(float4);
	     index++)
		add_record_form(float4[index], 0, RTK_F, RTK_F, RTK_F, RTK_F, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(float2);
	     index++)
		add_record_form(float2[index], 0, RTK_F, RTK_F, RTK_NONE, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(float2_64);
	     index++)
		add_record_form(float2_64[index], RTF_64, RTK_F, RTK_F, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("fcmpu", 0, RTK_CR, RTK_F, RTK_F, RTK_NONE, RTK_NONE);
	add_form("fcmpo", 0, RTK_CR, RTK_F, RTK_F, RTK_NONE, RTK_NONE);
	add_record_form("mffs", 0, RTK_F, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_record_form("mtfsf", 0, RTK_U8, RTK_F, RTK_NONE, RTK_NONE, RTK_NONE);

	/* The extended mnemonics: loads of constants, moves, subtraction, no-operation and trap. */
	add_form("li", 0, RTK_R, RTK_SI, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("lis", 0, RTK_R, RTK_SI, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("la", 0, RTK_R, RTK_MEM, RTK_NONE, RTK_NONE, RTK_NONE);
	add_record_form("mr", 0, RTK_R, RTK_R, RTK_NONE, RTK_NONE, RTK_NONE);
	add_record_form("not", 0, RTK_R, RTK_R, RTK_NONE, RTK_NONE, RTK_NONE);
	add_record_form("sub", 0, RTK_R, RTK_R, RTK_R, RTK_NONE, RTK_NONE);
	add_form("subi", 0, RTK_R, RTK_A, RTK_NSI, RTK_NONE, RTK_NONE);
	add_form("subis", 0, RTK_R, RTK_A, RTK_NSI, RTK_NONE, RTK_NONE);
	add_form("nop", 0, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("trap", 0, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("crset", 0, RTK_U5, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("crclr", 0, RTK_U5, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);

	/* The extended mnemonics: the rotates and shifts by a count. */
	for (index = 0;
	     index < ZC_COUNTOF(shift_names);
	     index++)
		add_record_form(shift_names[index], 0, RTK_R, RTK_R, RTK_U5, RTK_NONE, RTK_NONE);
	add_record_form("extlwi", RTF_EXTLWI, RTK_R, RTK_R, RTK_U5, RTK_U5, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(shift_names_64);
	     index++)
		add_record_form(shift_names_64[index], RTF_64, RTK_R, RTK_R, RTK_U6, RTK_NONE, RTK_NONE);

	/* The extended mnemonics: the compares, with the condition register field left out and written. */
	for (index = 0;
	     index < ZC_COUNTOF(compare_names);
	     index++) {
		add_form(compare_names[index], 0, RTK_R, RTK_R, RTK_NONE, RTK_NONE, RTK_NONE);
		add_form(compare_names[index], 0, RTK_CR, RTK_R, RTK_R, RTK_NONE, RTK_NONE);
	}
	add_form(compare_immediate[0], 0, RTK_R, RTK_SI, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form(compare_immediate[0], 0, RTK_CR, RTK_R, RTK_SI, RTK_NONE, RTK_NONE);
	add_form(compare_immediate[1], 0, RTK_R, RTK_UI, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form(compare_immediate[1], 0, RTK_CR, RTK_R, RTK_UI, RTK_NONE, RTK_NONE);
	for (index = 0;
	     index < ZC_COUNTOF(compare_names_64);
	     index++) {
		add_form(compare_names_64[index], RTF_64, RTK_R, RTK_R, RTK_NONE, RTK_NONE, RTK_NONE);
		add_form(compare_names_64[index], RTF_64, RTK_CR, RTK_R, RTK_R, RTK_NONE, RTK_NONE);
	}
	add_form(compare_immediate_64[0], RTF_64, RTK_R, RTK_SI, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form(compare_immediate_64[0], RTF_64, RTK_CR, RTK_R, RTK_SI, RTK_NONE, RTK_NONE);
	add_form(compare_immediate_64[1], RTF_64, RTK_R, RTK_UI, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form(compare_immediate_64[1], RTF_64, RTK_CR, RTK_R, RTK_UI, RTK_NONE, RTK_NONE);

	/* The extended mnemonics: the conditional branches by the bit they test, and the branches to a register. */
	for (index = 0;
	     index < ZC_COUNTOF(conditions);
	     index++) {
		add_form(conditions[index], 0, RTK_REL14, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
		add_form(conditions[index], 0, RTK_CR, RTK_REL14, RTK_NONE, RTK_NONE, RTK_NONE);
		strcpy(name, conditions[index]);
		strcat(name, "lr");
		add_form(name, 0, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
		add_form(name, 0, RTK_CR, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	}
	add_form("blr", 0, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("bctr", 0, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	add_form("bctrl", 0, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);

	/* The extended mnemonics of the special registers. */
	for (index = 0;
	     index < ZC_COUNTOF(named_register);
	     index++) {
		add_form(named_register[index], 0, RTK_R, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
		add_form(named_register_to[index], 0, RTK_R, RTK_NONE, RTK_NONE, RTK_NONE, RTK_NONE);
	}
}

/*
 * Makes the operands of an instruction satisfy the rules a field alone does not show: the invalid forms of the update loads and stores, the branch to the count register that does not decrement it, and the bounds of extlwi.
 */
static void
adjust_operands(
	const struct rt_form *form,
	struct ppc_asm_inst *inst)
{
	unsigned *base;
	unsigned target;

	/* Finds the base register of an update form: the second operand's base, or the second register of an indexed form. */
	base = NULL;
	if ((form->flags & (RTF_UPDATE_LOAD | RTF_UPDATE_STORE)) != 0) {
		if (inst->op[1].kind == PPC_OPD_MEM)
			base = &inst->op[1].base;
		else
			base = &inst->op[1].number;
	}

	/* The base of an update form is not r0, and for a load it is not the target either. */
	if (base != NULL) {
		target = inst->op[0].number;
		while (*base == 0 || ((form->flags & RTF_UPDATE_LOAD) != 0 && *base == target))
			*base = (*base + 1) % 32;
	}

	/* The count register is not decremented: BO has its bit of value 4 set. */
	if ((form->flags & RTF_CTR) != 0)
		inst->op[0].expr.value |= 4;

	/* extlwi takes n from 1 to 32, and b so that n + b is at most 32. */
	if ((form->flags & RTF_EXTLWI) != 0) {
		inst->op[2].expr.value = 1 + (int64_t)rt_below(32);
		inst->op[3].expr.value = (int64_t)rt_below((uint32_t)(33 - inst->op[2].expr.value));
	}
}

/*
 * Prints one round-trip failure in full, until the limit; the failures after that are only counted.
 */
static void
report_roundtrip(
	const char *what,
	const char *text,
	uint32_t word,
	const char *other)
{
	/* Past the limit the failure is counted and not printed. */
	if (rt_mismatches + rt_refused > RT_REPORT_LIMIT)
		return;

	/* The kind of failure, the text, the word and what came back. */
	fprintf(stderr, "roundtrip (%d-bit): %s: [%s] word %08lX other [%s]\n",
		rt_mode64 ? 64 : 32, what, text, (unsigned long)word, other);
}

/*
 * Builds one instruction of a form with random operands, and sends it round: text, word, text again, word again.
 */
static void
run_roundtrip_case(
	const struct rt_form *form)
{
	struct ppc_asm_inst inst;
	char text[TEXT_SIZE];
	char decoded[TEXT_SIZE];
	uint32_t word;
	uint32_t again;
	unsigned index;
	enum ppc_mode mode;
	int status;

	/* Builds the instruction with random operands of the form's kinds. */
	rt_cases++;
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = form->mnemonic;
	for (index = 0;
	     index < 5 && form->kind[index] != RTK_NONE;
	     index++) {
		inst.op[index] = rt_operand(form->kind[index]);
		inst.operand_count = index + 1;
	}
	adjust_operands(form, &inst);

	/* Writes its canonical text. */
	mode = PPC_MODE_32;
	if (rt_mode64)
		mode = PPC_MODE_64;
	status = ppc_format_inst(&inst, mode, text, sizeof(text));
	if (status != 0) {
		rt_mismatches++;
		report_roundtrip("the formatter refused", form->mnemonic, 0, "");
		return;
	}

	/* Assembles the text; a refusal of a form the encoder documents is a failure of its own. */
	word = 0;
	status = assemble_word(rt_mode64, text, &word);
	if (status != 0) {
		rt_refused++;
		report_roundtrip("the assembler refused", text, 0, "");
		return;
	}

	/* The decoder reads the word back. */
	decoded[0] = '\0';
	status = ppcdec_decode(word, rt_mode64, decoded, sizeof(decoded));
	if (status != 0) {
		rt_mismatches++;
		report_roundtrip("the decoder refused", text, word, "");
		return;
	}

	/* Its text is the text that was assembled. */
	if (strcmp(decoded, text) != 0) {
		rt_mismatches++;
		report_roundtrip("the decoder wrote another text", text, word, decoded);
		return;
	}

	/* Assembling the decoder's text gives the same word again. */
	again = 0;
	status = assemble_word(rt_mode64, decoded, &again);
	if (status != 0 || again != word) {
		rt_mismatches++;
		report_roundtrip("the second assembly differs", decoded, again, text);
		return;
	}
}

/*
 * Runs the round trip of instructions in one mode.
 *
 * Instructions with random operands are built from the table of forms with a generator of a fixed seed, written as canonical text, assembled, decoded, and assembled again.  The decoder's text must be the text that was assembled and the second assembly must give the same word.
 */
static void
run_roundtrip_random(
	int mode64,
	uint32_t seed)
{
	unsigned long case_index;

	/* Seeds the generator, builds the forms of the mode, and sets up the assembler. */
	rt_state = seed;
	rt_mode64 = mode64;
	rt_cases = 0;
	rt_mismatches = 0;
	rt_refused = 0;
	if (rt_diagnostic_stream == NULL)
		make_roundtrip_ops();
	build_forms();
	CHECK(rt_form_count >= 200);

	/* Runs each form in turn until enough instructions have been built. */
	for (case_index = 0;
	     case_index < ROUNDTRIP_CASES + rt_form_count;
	     case_index++)
		run_roundtrip_case(&rt_forms[case_index % rt_form_count]);

	/* Every instruction must come back; the count is printed so that a run that built too few is seen. */
	printf("test_roundtrip_random_%d: %lu instructions of %u forms, %lu mismatches, %lu refused by the assembler\n",
		mode64 ? 64 : 32, rt_cases, rt_form_count, rt_mismatches, rt_refused);
	CHECK(rt_cases >= ROUNDTRIP_CASES);
	CHECK_U64(rt_mismatches, 0);
	CHECK_U64(rt_refused, 0);
}

/*
 * Checks the round trip of instructions in the 64-bit mode.
 */
static void
test_roundtrip_random_64(void)
{
	/* The 64-bit mode has every form. */
	run_roundtrip_random(1, 0x2545F491UL);
}

/*
 * Checks the round trip of instructions in the 32-bit mode.
 */
static void
test_roundtrip_random_32(void)
{
	/* The 32-bit mode has the forms of the 32-bit architecture. */
	run_roundtrip_random(0, 0x1B873593UL);
}

/*
 * Tells whether the text is of an instruction the encoder does not write: its mnemonic, without the record dot, is in the table of those.
 */
static int
is_decoder_only(
	const char *text)
{
	char name[RT_NAME_SIZE];
	size_t length;
	size_t index;

	/* The mnemonic is the text up to the tab, and a record form is named by its mnemonic without the dot unless the dot is part of the name. */
	length = strcspn(text, "\t");
	if (length >= sizeof(name))
		length = sizeof(name) - 1;
	memcpy(name, text, length);
	name[length] = '\0';

	/* Looks the name up, with the dot and then without it. */
	for (index = 0;
	     index < ZC_COUNTOF(decoder_only_names);
	     index++) {
		if (strcmp(name, decoder_only_names[index]) == 0)
			return 1;
	}
	if (length > 0 && name[length - 1] == '.') {
		name[length - 1] = '\0';
		for (index = 0;
		     index < ZC_COUNTOF(decoder_only_names);
		     index++) {
			if (strcmp(name, decoder_only_names[index]) == 0)
				return 1;
		}
	}

	/* The encoder is expected to write this one. */
	return 0;
}

/*
 * Notes the mnemonic of a decoded text, so that the run shows how many instructions its random words reached.
 */
static void
note_mnemonic(
	const char *text,
	char names[][RT_NAME_SIZE],
	unsigned *count)
{
	char name[RT_NAME_SIZE];
	size_t length;
	unsigned index;

	/* The mnemonic is the text up to the tab. */
	length = strcspn(text, "\t");
	if (length >= sizeof(name))
		length = sizeof(name) - 1;
	memcpy(name, text, length);
	name[length] = '\0';

	/* Already seen. */
	for (index = 0;
	     index < *count;
	     index++) {
		if (strcmp(names[index], name) == 0)
			return;
	}

	/* A new one, if there is room. */
	if (*count < RT_NAME_MAX) {
		strcpy(names[*count], name);
		(*count)++;
	}
}

/*
 * Draws a random word for the byte round trip: some fields of a random word cleared, so that a useful share decodes, and the primary opcode taken from the opcode map half the time, so that every group is reached.
 */
static uint32_t
rt_random_word(void)
{
	uint32_t word;
	uint32_t choice;

	/* A random word, with half of them in an opcode of the map. */
	word = rt_next();
	choice = rt_next();
	if ((choice & 0x20U) != 0)
		word = (word & 0x03FFFFFFUL) | ((uint32_t)rt_primary_opcodes[rt_below((uint32_t)sizeof(rt_primary_opcodes))] << 26);

	/* The groups of bits that are reserved in many layouts are cleared by turns. */
	if ((choice & 1U) != 0)
		word &= ~(uint32_t)0x00000001UL;
	if ((choice & 2U) != 0)
		word &= ~(uint32_t)0x0000F800UL;
	if ((choice & 4U) != 0)
		word &= ~(uint32_t)0x001F0000UL;
	if ((choice & 8U) != 0)
		word &= ~(uint32_t)0x03E00000UL;
	if ((choice & 16U) != 0)
		word &= ~(uint32_t)0x000007C0UL;

	/* The word. */
	return word;
}

/*
 * Runs the byte round trip in one mode: random words that decode are assembled again.
 */
static void
run_random_roundtrip_words(
	int mode64,
	uint32_t seed)
{
	char names[RT_NAME_MAX][RT_NAME_SIZE];
	char refused[RT_NAME_MAX][RT_NAME_SIZE];
	char text[TEXT_SIZE];
	char decoded[TEXT_SIZE];
	unsigned long case_index;
	unsigned long accepted;
	unsigned long identical;
	unsigned long different;
	unsigned long failures;
	unsigned long refusals;
	unsigned name_count;
	unsigned refused_count;
	uint32_t word;
	uint32_t assembled;
	uint32_t again;
	int status;

	/* Seeds the generator. */
	rt_state = seed;
	rt_mode64 = mode64;
	if (rt_diagnostic_stream == NULL)
		make_roundtrip_ops();
	accepted = 0;
	identical = 0;
	different = 0;
	failures = 0;
	refusals = 0;
	name_count = 0;
	refused_count = 0;

	/* Takes each random word in turn. */
	for (case_index = 0;
	     case_index < ROUNDTRIP_WORD_CASES;
	     case_index++) {
		word = rt_random_word();

		/* Most words are outside the instruction set. */
		text[0] = '\0';
		status = ppcdec_decode(word, mode64, text, sizeof(text));
		if (status != 0)
			continue;
		accepted++;
		note_mnemonic(text, names, &name_count);

		/* The decoder's text assembles. */
		assembled = 0;
		status = assemble_word(mode64, text, &assembled);
		if (status != 0) {
			/* The instructions the encoder does not write are counted; a refusal of any other is a failure. */
			if (is_decoder_only(text)) {
				refusals++;
				continue;
			}
			failures++;
			note_mnemonic(text, refused, &refused_count);
			if (failures <= RT_REPORT_LIMIT)
				fprintf(stderr, "roundtrip words (%d-bit): the assembler refused [%s] decoded from %08lX\n",
					mode64 ? 64 : 32, text, (unsigned long)word);
			continue;
		}

		/* The word it gives decodes to the same text. */
		decoded[0] = '\0';
		status = ppcdec_decode(assembled, mode64, decoded, sizeof(decoded));
		if (status != 0 || strcmp(decoded, text) != 0) {
			failures++;
			if (failures <= RT_REPORT_LIMIT)
				fprintf(stderr, "roundtrip words (%d-bit): [%s] assembles to %08lX that decodes to [%s]\n",
					mode64 ? 64 : 32, text, (unsigned long)assembled, decoded);
			continue;
		}

		/* The text assembles to the same word every time. */
		again = 0;
		status = assemble_word(mode64, decoded, &again);
		if (status != 0 || again != assembled) {
			failures++;
			if (failures <= RT_REPORT_LIMIT)
				fprintf(stderr, "roundtrip words (%d-bit): [%s] assembles to a different word the second time\n",
					mode64 ? 64 : 32, text);
			continue;
		}

		/* The decoded word is the word the encoder writes. */
		if (assembled == word) {
			identical++;
			continue;
		}
		different++;
		if (different <= RT_REPORT_LIMIT)
			fprintf(stderr, "roundtrip words (%d-bit): [%s] from %08lX is written %08lX\n",
				mode64 ? 64 : 32, text, (unsigned long)word, (unsigned long)assembled);
	}

	/* The mnemonics the encoder refused, for the scope of the encoder. */
	if (refused_count != 0) {
		fprintf(stderr, "roundtrip words (%d-bit): mnemonics the assembler refused:", mode64 ? 64 : 32);
		for (case_index = 0;
		     case_index < refused_count;
		     case_index++)
			fprintf(stderr, " %s", refused[case_index]);
		fprintf(stderr, "\n");
	}

	/* The counts. */
	printf("test_roundtrip_words_%d: %lu of %lu words decoded in %u mnemonics: %lu written back identically, %lu written as another word, %lu not written by the encoder, %lu failures\n",
		mode64 ? 64 : 32, accepted, ROUNDTRIP_WORD_CASES, name_count, identical, different, refusals, failures);
	CHECK(accepted > ROUNDTRIP_WORD_CASES / 40);
	CHECK(name_count >= 100);
	CHECK(refusals > 0);
	CHECK_U64(failures, 0);
	CHECK_U64(different, 0);
}

/*
 * Checks that the words the decoder reads come back through the assembler in both modes.
 */
static void
test_roundtrip_words(void)
{
	/* The 64-bit mode reads every instruction. */
	run_random_roundtrip_words(1, 0x2545F491UL);

	/* The 32-bit mode reads those of the 32-bit architecture. */
	run_random_roundtrip_words(0, 0x1B873593UL);
}
