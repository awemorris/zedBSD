/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the 64-bit PowerPC relocation arithmetic against values worked out by hand from the table of the
 * ELF V2 ABI.
 *
 * The formulas are those of [ELFV2] 3.5.3 Table 3.2 (S + A, S + A - P, S + A - .TOC., G - .TOC., .TOC. and the
 * halves of them) with "+" and "-" as 64-bit modulus arithmetic and, from 3.5.2, #lo(x) = x & 0xffff, #hi(x) =
 * x >> 16 and #ha(x) = (x + 0x8000) >> 16 (arithmetic shifts), #higher(x) = (x >> 32) & 0xffff, #highera(x) =
 * ((x + 0x8000) >> 32) & 0xffff, #highest(x) = x >> 48 and #highesta(x) = (x + 0x8000) >> 48.  A type with an
 * asterisk in the table fails when the value does not fit: the half16 types need -32768..32767 (the upper 49 bits
 * all the same), the branches a multiple of 4 within -2^25..2^25-4 or -2^15..2^15-4.  The half16ds types write the
 * value unshifted and need a multiple of 4.  Each row of a table of cases says how its value follows from the
 * inputs, in hexadecimal.  A negative value is written as a signed 64-bit number, the form ppc_field_put reads.
 *
 * The TOC base of every case is 0x10018000, the start of a .got at 0x10010000 plus 0x8000 (3.3 "TOC").
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "ppc/ppc.h"

/*
 * One relocation and its expected answer.
 *
 * The inputs are the fields of struct ppc_reloc_input (the TOC base is TOCB); ok is 0 when the computation succeeds
 * (then value and field are expected) and -1 when it is refused (then the value is expected to be 0, the field
 * PPC_FIELD_NONE and a message that contains text).
 */
struct reloc_case {
	const char *name;
	uint32_t type;
	uint64_t S, P, G;
	int64_t A;
	unsigned local;
	int ok;
	uint64_t value;
	enum ppc_field field;
	const char *text;
};

/* The TOC base of every case. */
#define TOCB	((uint64_t)0x10018000U)

/* The 64-bit patterns of a few negative values, so the rows read like the arithmetic. */
#define NEG(n)	((uint64_t)(-(int64_t)(n)))

/* A 64-bit number from its two halves. */
#define Q(high, low)	((((uint64_t)(high)) << 32) | (uint64_t)(low))

/* A row that succeeds with a value and a field. */
#define GOOD(name, type, S, P, G, A, local, value, field)	{ name, type, S, P, G, A, local, 0, value, field, NULL }

/* A row that is refused with a message that contains text. */
#define BAD(name, type, S, P, G, A, local, text)	{ name, type, S, P, G, A, local, -1, 0, PPC_FIELD_NONE, text }

/*
 * The cases, in the order of the table of the ABI.
 */
static const struct reloc_case value_cases[] = {
	/* NONE writes nothing, whatever the inputs. */
	GOOD("none", ZC_R_PPC64_NONE, 0x1000, 0x2000, 0x4000, 7, 8, 0, PPC_FIELD_NONE),

	/* ADDR64: S + A = 0x1122334455667788 + 0x10. */
	GOOD("addr64 plain", ZC_R_PPC64_ADDR64, Q(0x11223344U, 0x55667788U), 0x5000, 0, 0x10, 0, Q(0x11223344U, 0x55667798U), PPC_FIELD_DWORD64),
	/* ADDR64 with a negative addend: 0x1000 - 8 = 0xFF8. */
	GOOD("addr64 negative addend", ZC_R_PPC64_ADDR64, 0x1000, 0, 0, -8, 0, 0xFF8, PPC_FIELD_DWORD64),
	/* ADDR64 across the top of the 64-bit space: 0xFFFFFFFFFFFFFFF0 + 0x20 is 0x10 modulo 2^64. */
	GOOD("addr64 wraps above", ZC_R_PPC64_ADDR64, Q(0xFFFFFFFFU, 0xFFFFFFF0U), 0, 0, 0x20, 0, 0x10, PPC_FIELD_DWORD64),
	/* ADDR64 below zero: 0 - 1 is all ones. */
	GOOD("addr64 wraps below", ZC_R_PPC64_ADDR64, 0, 0, 0, -1, 0, Q(0xFFFFFFFFU, 0xFFFFFFFFU), PPC_FIELD_DWORD64),
	/* ADDR64 takes no local entry offset: a pointer to a function is its global entry. */
	GOOD("addr64 no local entry", ZC_R_PPC64_ADDR64, 0x2000, 0, 0, 0, 8, 0x2000, PPC_FIELD_DWORD64),

	/* ADDR32: S + A = 0x10000000 + 0x10. */
	GOOD("addr32 plain", ZC_R_PPC64_ADDR32, 0x10000000U, 0, 0, 0x10, 0, 0x10000010U, PPC_FIELD_WORD32),
	/* ADDR32 at the top of the unsigned range: 0xFFFFFFFF. */
	GOOD("addr32 top", ZC_R_PPC64_ADDR32, 0xFFFFFFFFU, 0, 0, 0, 0, 0xFFFFFFFFU, PPC_FIELD_WORD32),
	/* ADDR32 with a negative addend: 0x1000 - 4 = 0xFFC. */
	GOOD("addr32 negative addend", ZC_R_PPC64_ADDR32, 0x1000, 0, 0, -4, 0, 0xFFC, PPC_FIELD_WORD32),
	/* ADDR32 one past the unsigned range: 0xFFFFFFFF + 1 = 0x100000000. */
	BAD("addr32 above", ZC_R_PPC64_ADDR32, 0xFFFFFFFFU, 0, 0, 1, 0, "fit"),
	/* ADDR32 of a symbol past 32 bits: 0x100000005. */
	BAD("addr32 high bits", ZC_R_PPC64_ADDR32, Q(1, 5), 0, 0, 0, 0, "fit"),
	/* ADDR32 at the bottom of the signed range: -0x80000000. */
	GOOD("addr32 bottom", ZC_R_PPC64_ADDR32, NEG(0x80000000U), 0, 0, 0, 0, NEG(0x80000000U), PPC_FIELD_WORD32),
	/* ADDR32 one below it: -0x80000001. */
	BAD("addr32 below", ZC_R_PPC64_ADDR32, NEG(0x80000000U), 0, 0, -1, 0, "fit"),

	/* REL24: S + A - P = 0x10001000 - 0x10000000 = 0x1000 bytes. */
	GOOD("rel24 forward", ZC_R_PPC64_REL24, 0x10001000U, 0x10000000U, 0, 0, 0, 0x1000, PPC_FIELD_LOW24),
	/* REL24 backward: 0x10000000 - 0x10001000 = -0x1000. */
	GOOD("rel24 backward", ZC_R_PPC64_REL24, 0x10000000U, 0x10001000U, 0, 0, 0, NEG(0x1000), PPC_FIELD_LOW24),
	/* REL24 with an addend: 0x2000 - 4 - 0x1000 = 0xFFC. */
	GOOD("rel24 addend", ZC_R_PPC64_REL24, 0x2000, 0x1000, 0, -4, 0, 0xFFC, PPC_FIELD_LOW24),
	/* REL24 to the place itself. */
	GOOD("rel24 zero", ZC_R_PPC64_REL24, 0x5000, 0x5000, 0, 0, 0, 0, PPC_FIELD_LOW24),
	/* REL24 at the top of the range: 0x1FFFFFC is 33554428 bytes forward. */
	GOOD("rel24 top", ZC_R_PPC64_REL24, 0x10000000U + 0x1FFFFFC, 0x10000000U, 0, 0, 0, 0x1FFFFFC, PPC_FIELD_LOW24),
	/* REL24 at the bottom of the range: -0x2000000 is -33554432 bytes. */
	GOOD("rel24 bottom", ZC_R_PPC64_REL24, 0x10000000U, 0x10000000U + 0x2000000, 0, 0, 0, NEG(0x2000000), PPC_FIELD_LOW24),
	/* REL24 one word above the range: 0x2000000 bytes. */
	BAD("rel24 above", ZC_R_PPC64_REL24, 0x10000000U + 0x2000000, 0x10000000U, 0, 0, 0, "range"),
	/* REL24 one word below the range: -0x2000004 bytes. */
	BAD("rel24 below", ZC_R_PPC64_REL24, 0x10000000U, 0x10000000U + 0x2000004, 0, 0, 0, "range"),
	/* REL24 of a distance that is no multiple of 4: 0x1002 - 0x1000. */
	BAD("rel24 misaligned two", ZC_R_PPC64_REL24, 0x1002, 0x1000, 0, 0, 0, "multiple of 4"),
	/* REL24 of an odd distance: 0x1001 - 0x1000. */
	BAD("rel24 misaligned one", ZC_R_PPC64_REL24, 0x1001, 0x1000, 0, 0, 0, "multiple of 4"),
	/* REL24 between addresses past 32 bits: 0x140001000 - 0x140000000 = 0x1000. */
	GOOD("rel24 high addresses", ZC_R_PPC64_REL24, Q(1, 0x40001000U), Q(1, 0x40000000U), 0, 0, 0, 0x1000, PPC_FIELD_LOW24),
	/* REL24 across the top of the 64-bit space: 0x10 - 0xFFFFFFFFFFFFFFF0 is 0x20 modulo 2^64. */
	GOOD("rel24 wraps", ZC_R_PPC64_REL24, 0x10, Q(0xFFFFFFFFU, 0xFFFFFFF0U), 0, 0, 0, 0x20, PPC_FIELD_LOW24),
	/* REL24 4 GiB away is far out of range: 0x100000000. */
	BAD("rel24 far", ZC_R_PPC64_REL24, Q(1, 0), 0, 0, 0, 0, "range"),
	/* REL24 to a symbol with a local entry point 8 bytes in: S + 8 + A - P = 0x10002000 + 8 - 0x10000000 = 0x2008. */
	GOOD("rel24 local entry", ZC_R_PPC64_REL24, 0x10002000U, 0x10000000U, 0, 0, 8, 0x2008, PPC_FIELD_LOW24),
	/* REL24 with the local entry offset 8 and the addend -4: 0x2000 + 8 - 4 = 0x2004. */
	GOOD("rel24 local entry addend", ZC_R_PPC64_REL24, 0x10002000U, 0x10000000U, 0, -4, 8, 0x2004, PPC_FIELD_LOW24),
	/* REL24 with a local entry offset of 4 (the smallest nonzero one): 0x2000 + 4 = 0x2004. */
	GOOD("rel24 local entry four", ZC_R_PPC64_REL24, 0x10002000U, 0x10000000U, 0, 0, 4, 0x2004, PPC_FIELD_LOW24),
	/* The local entry offset counts against the range: 0x1FFFFFC + 4 = 0x2000000 is one word too far. */
	BAD("rel24 local entry above", ZC_R_PPC64_REL24, 0x10000000U + 0x1FFFFFC, 0x10000000U, 0, 0, 4, "range"),
	/* The local entry offset counts against the alignment: 0x1000 + 1 + 4 = 0x1005. */
	BAD("rel24 local entry misaligned", ZC_R_PPC64_REL24, 0x2000, 0x1000, 0, 1, 4, "multiple of 4"),
	/* The local entry offset can bring a backward branch back into range: -0x2000004 + 4 = -0x2000000. */
	GOOD("rel24 local entry bottom", ZC_R_PPC64_REL24, 0x10000000U, 0x10000000U + 0x2000004, 0, 0, 4, NEG(0x2000000), PPC_FIELD_LOW24),

	/* REL14: S + A - P = 0x2000 - 0x1000 = 0x1000 bytes. */
	GOOD("rel14 forward", ZC_R_PPC64_REL14, 0x2000, 0x1000, 0, 0, 0, 0x1000, PPC_FIELD_LOW14),
	/* REL14 backward: 0x1000 - 0x2000 = -0x1000. */
	GOOD("rel14 backward", ZC_R_PPC64_REL14, 0x1000, 0x2000, 0, 0, 0, NEG(0x1000), PPC_FIELD_LOW14),
	/* REL14 at the top of the range: 0x7FFC is 32764 bytes. */
	GOOD("rel14 top", ZC_R_PPC64_REL14, 0x1000 + 0x7FFC, 0x1000, 0, 0, 0, 0x7FFC, PPC_FIELD_LOW14),
	/* REL14 at the bottom of the range: -0x8000 is -32768 bytes. */
	GOOD("rel14 bottom", ZC_R_PPC64_REL14, 0x1000, 0x1000 + 0x8000, 0, 0, 0, NEG(0x8000), PPC_FIELD_LOW14),
	/* REL14 one word above the range: 0x8000 bytes. */
	BAD("rel14 above", ZC_R_PPC64_REL14, 0x1000 + 0x8000, 0x1000, 0, 0, 0, "range"),
	/* REL14 one word below the range: -0x8004 bytes. */
	BAD("rel14 below", ZC_R_PPC64_REL14, 0x1000, 0x1000 + 0x8004, 0, 0, 0, "range"),
	/* REL14 of a distance that is no multiple of 4: 0x7FFE. */
	BAD("rel14 misaligned", ZC_R_PPC64_REL14, 0x1000 + 0x7FFE, 0x1000, 0, 0, 0, "multiple of 4"),
	/* REL14 with an addend that makes it misaligned: 0x2000 + 1 - 0x1000. */
	BAD("rel14 addend misaligned", ZC_R_PPC64_REL14, 0x2000, 0x1000, 0, 1, 0, "multiple of 4"),
	/* REL14 with an aligned addend: 0x2000 - 4 - 0x1000 = 0xFFC. */
	GOOD("rel14 addend", ZC_R_PPC64_REL14, 0x2000, 0x1000, 0, -4, 0, 0xFFC, PPC_FIELD_LOW14),
	/* REL14 goes to the local entry point too: 0x2000 + 8 - 0x1000 = 0x1008. */
	GOOD("rel14 local entry", ZC_R_PPC64_REL14, 0x2000, 0x1000, 0, 0, 8, 0x1008, PPC_FIELD_LOW14),
	/* REL14 with the local entry offset 4 and addend -4: 0x2000 + 4 - 4 - 0x1000 = 0x1000. */
	GOOD("rel14 local entry addend", ZC_R_PPC64_REL14, 0x2000, 0x1000, 0, -4, 4, 0x1000, PPC_FIELD_LOW14),
	/* The local entry offset counts against the REL14 range: 0x7FFC + 4 = 0x8000 is out of range. */
	BAD("rel14 local entry above", ZC_R_PPC64_REL14, 0x1000 + 0x7FFC, 0x1000, 0, 0, 4, "range"),

	/* REL32: S + A - P; 0x2000 - 4 - 0x1000 = 0xFFC. */
	GOOD("rel32 forward", ZC_R_PPC64_REL32, 0x2000, 0x1000, 0, -4, 0, 0xFFC, PPC_FIELD_WORD32),
	/* REL32 backward: 0x1000 - 0x2000 = -0x1000, the 64-bit pattern of which ppc_field_put cuts to 32 bits. */
	GOOD("rel32 backward", ZC_R_PPC64_REL32, 0x1000, 0x2000, 0, 0, 0, NEG(0x1000), PPC_FIELD_WORD32),
	/* REL32 at the top of the signed range: 0x80000FFF - 0x1000 = 0x7FFFFFFF. */
	GOOD("rel32 top", ZC_R_PPC64_REL32, 0x80000FFFU, 0x1000, 0, 0, 0, 0x7FFFFFFF, PPC_FIELD_WORD32),
	/* REL32 one above it: 0x80001000 - 0x1000 = 0x80000000. */
	BAD("rel32 above", ZC_R_PPC64_REL32, 0x80001000U, 0x1000, 0, 0, 0, "fit"),
	/* REL32 at the bottom of the signed range: 0x1000 - 0x80001000 = -0x80000000. */
	GOOD("rel32 bottom", ZC_R_PPC64_REL32, 0x1000, 0x80001000U, 0, 0, 0, NEG(0x80000000U), PPC_FIELD_WORD32),
	/* REL32 one below it: 0x1000 - 0x80001001 = -0x80000001. */
	BAD("rel32 below", ZC_R_PPC64_REL32, 0x1000, 0x80001001U, 0, 0, 0, "fit"),

	/* REL64: S + A - P = 0x200000000000 - 0x1000 = 0x1FFFFFFFF000. */
	GOOD("rel64 forward", ZC_R_PPC64_REL64, Q(0x2000U, 0), 0x1000, 0, 0, 0, Q(0x1FFFU, 0xFFFFF000U), PPC_FIELD_DWORD64),
	/* REL64 backward: 0x1000 - 0x2000 = -0x1000. */
	GOOD("rel64 backward", ZC_R_PPC64_REL64, 0x1000, 0x2000, 0, 0, 0, NEG(0x1000), PPC_FIELD_DWORD64),
	/* REL64 with an addend: 0x2000 + 0x10 - 0x1000 = 0x1010. */
	GOOD("rel64 addend", ZC_R_PPC64_REL64, 0x2000, 0x1000, 0, 0x10, 0, 0x1010, PPC_FIELD_DWORD64),

	/* TOC: the TOC base itself, whatever S is. */
	GOOD("toc base", ZC_R_PPC64_TOC, 0x5555, 0x6666, 0x7777, 0, 0, 0x10018000U, PPC_FIELD_DWORD64),
	/* TOC with an addend: 0x10018000 + 0x20. */
	GOOD("toc addend", ZC_R_PPC64_TOC, 0x5555, 0, 0, 0x20, 0, 0x10018020U, PPC_FIELD_DWORD64),
	/* TOC with a negative addend: 0x10018000 - 0x8000 = 0x10010000, the start of the .got. */
	GOOD("toc negative addend", ZC_R_PPC64_TOC, 0, 0, 0, -0x8000, 0, 0x10010000U, PPC_FIELD_DWORD64),

	/* TOC16: S + A - .TOC.; (0x10018000 + 0x1000) - 0x10018000 = 0x1000. */
	GOOD("toc16 positive", ZC_R_PPC64_TOC16, TOCB + 0x1000, 0, 0, 0, 0, 0x1000, PPC_FIELD_HALF16),
	/* TOC16 below the base: 0x10018000 - 0x10 - 0x10018000 = -0x10. */
	GOOD("toc16 negative", ZC_R_PPC64_TOC16, TOCB - 0x10, 0, 0, 0, 0, NEG(0x10), PPC_FIELD_HALF16),
	/* TOC16 with an addend: 0x1000 + 0x20 = 0x1020. */
	GOOD("toc16 addend", ZC_R_PPC64_TOC16, TOCB + 0x1000, 0, 0, 0x20, 0, 0x1020, PPC_FIELD_HALF16),
	/* TOC16 with a negative addend: 0x1000 - 0x2000 = -0x1000. */
	GOOD("toc16 negative addend", ZC_R_PPC64_TOC16, TOCB + 0x1000, 0, 0, -0x2000, 0, NEG(0x1000), PPC_FIELD_HALF16),
	/* TOC16 at the top of the signed range: 0x7FFF. */
	GOOD("toc16 top", ZC_R_PPC64_TOC16, TOCB + 0x7FFF, 0, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	/* TOC16 one above it: 0x8000. */
	BAD("toc16 above", ZC_R_PPC64_TOC16, TOCB + 0x8000, 0, 0, 0, 0, "fit"),
	/* TOC16 at the bottom of the signed range: -0x8000. */
	GOOD("toc16 bottom", ZC_R_PPC64_TOC16, TOCB - 0x8000, 0, 0, 0, 0, NEG(0x8000), PPC_FIELD_HALF16),
	/* TOC16 one below it: -0x8001. */
	BAD("toc16 below", ZC_R_PPC64_TOC16, TOCB - 0x8001, 0, 0, 0, 0, "fit"),

	/* TOC16_LO, _HI and _HA of the offset 0x12348000: #lo 0x8000, #hi 0x1234, #ha 0x1235. */
	GOOD("toc16 lo", ZC_R_PPC64_TOC16_LO, TOCB + 0x12348000U, 0, 0, 0, 0, 0x8000, PPC_FIELD_HALF16),
	GOOD("toc16 hi", ZC_R_PPC64_TOC16_HI, TOCB + 0x12348000U, 0, 0, 0, 0, 0x1234, PPC_FIELD_HALF16),
	GOOD("toc16 ha", ZC_R_PPC64_TOC16_HA, TOCB + 0x12348000U, 0, 0, 0, 0, 0x1235, PPC_FIELD_HALF16),
	/* The #ha boundary, just below the carry: the offset 0x12347FFF has #lo 0x7FFF, #hi and #ha 0x1234. */
	GOOD("toc16 lo below carry", ZC_R_PPC64_TOC16_LO, TOCB + 0x12347FFFU, 0, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	GOOD("toc16 hi below carry", ZC_R_PPC64_TOC16_HI, TOCB + 0x12347FFFU, 0, 0, 0, 0, 0x1234, PPC_FIELD_HALF16),
	GOOD("toc16 ha below carry", ZC_R_PPC64_TOC16_HA, TOCB + 0x12347FFFU, 0, 0, 0, 0, 0x1234, PPC_FIELD_HALF16),
	/* The #ha boundary built from the addend: the offset 0 + 0x8000 has #lo 0x8000, #hi 0, #ha 1. */
	GOOD("toc16 lo addend", ZC_R_PPC64_TOC16_LO, TOCB, 0, 0, 0x8000, 0, 0x8000, PPC_FIELD_HALF16),
	GOOD("toc16 hi addend", ZC_R_PPC64_TOC16_HI, TOCB, 0, 0, 0x8000, 0, 0, PPC_FIELD_HALF16),
	GOOD("toc16 ha addend", ZC_R_PPC64_TOC16_HA, TOCB, 0, 0, 0x8000, 0, 1, PPC_FIELD_HALF16),
	/* The addend moves the offset: 0x100 + 0x10 = 0x110 (#lo), and 0x18000 gives #hi 1 and #ha (0x18000 + 0x8000) >> 16 = 2. */
	GOOD("toc16 lo small addend", ZC_R_PPC64_TOC16_LO, TOCB + 0x100, 0, 0, 0x10, 0, 0x110, PPC_FIELD_HALF16),
	GOOD("toc16 hi big addend", ZC_R_PPC64_TOC16_HI, TOCB, 0, 0, 0x18000, 0, 1, PPC_FIELD_HALF16),
	GOOD("toc16 ha big addend", ZC_R_PPC64_TOC16_HA, TOCB, 0, 0, 0x18000, 0, 2, PPC_FIELD_HALF16),
	/* The offset -0x8000: #lo 0x8000, #hi is -0x8000 >> 16 = -1, #ha is (-0x8000 + 0x8000) >> 16 = 0. */
	GOOD("toc16 lo minus 8000", ZC_R_PPC64_TOC16_LO, TOCB - 0x8000, 0, 0, 0, 0, 0x8000, PPC_FIELD_HALF16),
	GOOD("toc16 hi minus 8000", ZC_R_PPC64_TOC16_HI, TOCB - 0x8000, 0, 0, 0, 0, NEG(1), PPC_FIELD_HALF16),
	GOOD("toc16 ha minus 8000", ZC_R_PPC64_TOC16_HA, TOCB - 0x8000, 0, 0, 0, 0, 0, PPC_FIELD_HALF16),
	/* The offset -0x8001: #lo 0x7FFF, #hi -1, #ha (-0x8001 + 0x8000) >> 16 = -1 >> 16 = -1. */
	GOOD("toc16 lo minus 8001", ZC_R_PPC64_TOC16_LO, TOCB - 0x8001, 0, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	GOOD("toc16 hi minus 8001", ZC_R_PPC64_TOC16_HI, TOCB - 0x8001, 0, 0, 0, 0, NEG(1), PPC_FIELD_HALF16),
	GOOD("toc16 ha minus 8001", ZC_R_PPC64_TOC16_HA, TOCB - 0x8001, 0, 0, 0, 0, NEG(1), PPC_FIELD_HALF16),
	/* The offset -4: #lo 0xFFFC, #hi -1, #ha (-4 + 0x8000) >> 16 = 0. */
	GOOD("toc16 lo minus 4", ZC_R_PPC64_TOC16_LO, TOCB - 4, 0, 0, 0, 0, 0xFFFC, PPC_FIELD_HALF16),
	GOOD("toc16 hi minus 4", ZC_R_PPC64_TOC16_HI, TOCB - 4, 0, 0, 0, 0, NEG(1), PPC_FIELD_HALF16),
	GOOD("toc16 ha minus 4", ZC_R_PPC64_TOC16_HA, TOCB - 4, 0, 0, 0, 0, 0, PPC_FIELD_HALF16),
	/* The offset 0x7FFF7FFF: #hi 0x7FFF, #ha (0x7FFF7FFF + 0x8000) >> 16 = 0x7FFF. */
	GOOD("toc16 hi top", ZC_R_PPC64_TOC16_HI, TOCB + 0x7FFF7FFFU, 0, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	GOOD("toc16 ha top", ZC_R_PPC64_TOC16_HA, TOCB + 0x7FFF7FFFU, 0, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	/* The offset 0x7FFF8000: #hi 0x7FFF still fits, #ha (0x7FFF8000 + 0x8000) >> 16 = 0x8000 does not. */
	GOOD("toc16 hi last", ZC_R_PPC64_TOC16_HI, TOCB + 0x7FFF8000U, 0, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	BAD("toc16 ha above", ZC_R_PPC64_TOC16_HA, TOCB + 0x7FFF8000U, 0, 0, 0, 0, "fit"),
	/* The offset 0x80000000: #hi 0x8000 does not fit. */
	BAD("toc16 hi above", ZC_R_PPC64_TOC16_HI, TOCB + 0x80000000U, 0, 0, 0, 0, "fit"),
	/* The offset -0x80000000: #hi -0x8000 fits; #ha (-0x80000000 + 0x8000) >> 16 = -0x7FFF8000 >> 16 = -0x8000 (rounded down) fits too. */
	GOOD("toc16 hi bottom", ZC_R_PPC64_TOC16_HI, TOCB - 0x80000000U, 0, 0, 0, 0, NEG(0x8000), PPC_FIELD_HALF16),
	GOOD("toc16 ha bottom", ZC_R_PPC64_TOC16_HA, TOCB - 0x80000000U, 0, 0, 0, 0, NEG(0x8000), PPC_FIELD_HALF16),
	/* The offset -0x80000001: #hi is -0x80000001 >> 16 = -0x8001, which does not fit; #ha (-0x7FFF8001) >> 16 = -0x8000 does. */
	BAD("toc16 hi below", ZC_R_PPC64_TOC16_HI, TOCB - 0x80000001U, 0, 0, 0, 0, "fit"),
	GOOD("toc16 ha below", ZC_R_PPC64_TOC16_HA, TOCB - 0x80000001U, 0, 0, 0, 0, NEG(0x8000), PPC_FIELD_HALF16),
	/* The offset -0x80008000 is the last one #ha takes: (-0x80008000 + 0x8000) >> 16 = -0x8000. */
	GOOD("toc16 ha last below", ZC_R_PPC64_TOC16_HA, TOCB - 0x80008000U, 0, 0, 0, 0, NEG(0x8000), PPC_FIELD_HALF16),
	/* The offset -0x80008001: #ha (-0x80008001 + 0x8000) >> 16 = -0x80000001 >> 16 = -0x8001 does not fit. */
	BAD("toc16 ha under", ZC_R_PPC64_TOC16_HA, TOCB - 0x80008001U, 0, 0, 0, 0, "fit"),
	/* An offset past 32 bits: 0x100000000 has #hi 0x10000. */
	BAD("toc16 hi far", ZC_R_PPC64_TOC16_HI, TOCB + Q(1, 0), 0, 0, 0, 0, "fit"),

	/* TOC16_DS: the value is not shifted; 0x1000 is a multiple of 4. */
	GOOD("toc16 ds", ZC_R_PPC64_TOC16_DS, TOCB + 0x1000, 0, 0, 0, 0, 0x1000, PPC_FIELD_HALF16DS),
	/* TOC16_DS below the base: -0x1000. */
	GOOD("toc16 ds negative", ZC_R_PPC64_TOC16_DS, TOCB - 0x1000, 0, 0, 0, 0, NEG(0x1000), PPC_FIELD_HALF16DS),
	/* TOC16_DS with an addend of 4: 0x1004. */
	GOOD("toc16 ds addend", ZC_R_PPC64_TOC16_DS, TOCB + 0x1000, 0, 0, 4, 0, 0x1004, PPC_FIELD_HALF16DS),
	/* TOC16_DS of 0x1002 is not a multiple of 4. */
	BAD("toc16 ds misaligned", ZC_R_PPC64_TOC16_DS, TOCB + 0x1002, 0, 0, 0, 0, "multiple of 4"),
	/* TOC16_DS of 0x1001 and 0x1003, whose bit 0 is set. */
	BAD("toc16 ds odd one", ZC_R_PPC64_TOC16_DS, TOCB + 0x1001, 0, 0, 0, 0, "multiple of 4"),
	BAD("toc16 ds odd three", ZC_R_PPC64_TOC16_DS, TOCB + 0x1003, 0, 0, 0, 0, "multiple of 4"),
	/* TOC16_DS made misaligned by the addend: 0x1000 + 2. */
	BAD("toc16 ds addend misaligned", ZC_R_PPC64_TOC16_DS, TOCB + 0x1000, 0, 0, 2, 0, "multiple of 4"),
	/* TOC16_DS at the top of the range: 0x7FFC. */
	GOOD("toc16 ds top", ZC_R_PPC64_TOC16_DS, TOCB + 0x7FFC, 0, 0, 0, 0, 0x7FFC, PPC_FIELD_HALF16DS),
	/* TOC16_DS one word above it: 0x8000. */
	BAD("toc16 ds above", ZC_R_PPC64_TOC16_DS, TOCB + 0x8000, 0, 0, 0, 0, "fit"),
	/* TOC16_DS at the bottom of the range: -0x8000. */
	GOOD("toc16 ds bottom", ZC_R_PPC64_TOC16_DS, TOCB - 0x8000, 0, 0, 0, 0, NEG(0x8000), PPC_FIELD_HALF16DS),
	/* TOC16_DS one word below it: -0x8004. */
	BAD("toc16 ds below", ZC_R_PPC64_TOC16_DS, TOCB - 0x8004, 0, 0, 0, 0, "fit"),
	/* TOC16_LO_DS of the offset 0x12348000: #lo 0x8000 (a multiple of 4). */
	GOOD("toc16 lo ds", ZC_R_PPC64_TOC16_LO_DS, TOCB + 0x12348000U, 0, 0, 0, 0, 0x8000, PPC_FIELD_HALF16DS),
	/* TOC16_LO_DS of 0x12348004: #lo 0x8004. */
	GOOD("toc16 lo ds four", ZC_R_PPC64_TOC16_LO_DS, TOCB + 0x12348004U, 0, 0, 0, 0, 0x8004, PPC_FIELD_HALF16DS),
	/* TOC16_LO_DS of -4: #lo 0xFFFC. */
	GOOD("toc16 lo ds minus 4", ZC_R_PPC64_TOC16_LO_DS, TOCB - 4, 0, 0, 0, 0, 0xFFFC, PPC_FIELD_HALF16DS),
	/* TOC16_LO_DS with an addend: 0x1000 + 0x10 = 0x1010. */
	GOOD("toc16 lo ds addend", ZC_R_PPC64_TOC16_LO_DS, TOCB + 0x1000, 0, 0, 0x10, 0, 0x1010, PPC_FIELD_HALF16DS),
	/* TOC16_LO_DS of 0: 0. */
	GOOD("toc16 lo ds zero", ZC_R_PPC64_TOC16_LO_DS, TOCB, 0, 0, 0, 0, 0, PPC_FIELD_HALF16DS),
	/* TOC16_LO_DS of 0x12348001, 0x12348002 and 0x12348003 are not multiples of 4. */
	BAD("toc16 lo ds one", ZC_R_PPC64_TOC16_LO_DS, TOCB + 0x12348001U, 0, 0, 0, 0, "multiple of 4"),
	BAD("toc16 lo ds two", ZC_R_PPC64_TOC16_LO_DS, TOCB + 0x12348002U, 0, 0, 0, 0, "multiple of 4"),
	BAD("toc16 lo ds three", ZC_R_PPC64_TOC16_LO_DS, TOCB + 0x12348003U, 0, 0, 0, 0, "multiple of 4"),

	/* GOT16: G - .TOC.; the slot at 0x10018010 is 0x10 from the TOC base, and the addend 100 and S play no part. */
	GOOD("got16 slot", ZC_R_PPC64_GOT16, 0x77777, 0, TOCB + 0x10, 100, 0, 0x10, PPC_FIELD_HALF16),
	/* GOT16 with the slot below the TOC base: -0x10. */
	GOOD("got16 below base", ZC_R_PPC64_GOT16, 0, 0, TOCB - 0x10, 0, 0, NEG(0x10), PPC_FIELD_HALF16),
	/* GOT16 at the top of the signed range: 0x7FFF. */
	GOOD("got16 top", ZC_R_PPC64_GOT16, 0, 0, TOCB + 0x7FFF, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	/* GOT16 one above it: 0x8000. */
	BAD("got16 above", ZC_R_PPC64_GOT16, 0, 0, TOCB + 0x8000, 0, 0, "fit"),
	/* GOT16 at the bottom of the signed range: -0x8000. */
	GOOD("got16 bottom", ZC_R_PPC64_GOT16, 0, 0, TOCB - 0x8000, 0, 0, NEG(0x8000), PPC_FIELD_HALF16),
	/* GOT16 one below it: -0x8001. */
	BAD("got16 below", ZC_R_PPC64_GOT16, 0, 0, TOCB - 0x8001, 0, 0, "fit"),
	/* GOT16_LO, _HI and _HA of the offset 0x12348000 (the addend 0x18000 and S 0x3000 do not reach the answer). */
	GOOD("got16 lo", ZC_R_PPC64_GOT16_LO, 0x3000, 0, TOCB + 0x12348000U, 0x18000, 0, 0x8000, PPC_FIELD_HALF16),
	GOOD("got16 hi", ZC_R_PPC64_GOT16_HI, 0x3000, 0, TOCB + 0x12348000U, 0x18000, 0, 0x1234, PPC_FIELD_HALF16),
	GOOD("got16 ha", ZC_R_PPC64_GOT16_HA, 0x3000, 0, TOCB + 0x12348000U, 0x18000, 0, 0x1235, PPC_FIELD_HALF16),
	/* The offset 0x12347FFF: no carry, #lo 0x7FFF, #hi and #ha 0x1234. */
	GOOD("got16 lo below carry", ZC_R_PPC64_GOT16_LO, 0, 0, TOCB + 0x12347FFFU, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	GOOD("got16 ha below carry", ZC_R_PPC64_GOT16_HA, 0, 0, TOCB + 0x12347FFFU, 0, 0, 0x1234, PPC_FIELD_HALF16),
	/* The offset -0x8000: #lo 0x8000, #hi -1, #ha 0. */
	GOOD("got16 lo minus", ZC_R_PPC64_GOT16_LO, 0, 0, TOCB - 0x8000, 0, 0, 0x8000, PPC_FIELD_HALF16),
	GOOD("got16 hi minus", ZC_R_PPC64_GOT16_HI, 0, 0, TOCB - 0x8000, 0, 0, NEG(1), PPC_FIELD_HALF16),
	GOOD("got16 ha minus", ZC_R_PPC64_GOT16_HA, 0, 0, TOCB - 0x8000, 0, 0, 0, PPC_FIELD_HALF16),
	/* The offset 0x7FFF8000: #hi 0x7FFF fits, #ha 0x8000 does not. */
	GOOD("got16 hi last", ZC_R_PPC64_GOT16_HI, 0, 0, TOCB + 0x7FFF8000U, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	BAD("got16 ha above", ZC_R_PPC64_GOT16_HA, 0, 0, TOCB + 0x7FFF8000U, 0, 0, "fit"),
	/* The offset 0x80000000: #hi 0x8000 does not fit. */
	BAD("got16 hi above", ZC_R_PPC64_GOT16_HI, 0, 0, TOCB + 0x80000000U, 0, 0, "fit"),
	/* GOT16_DS: the offset 0x20 is a multiple of 4. */
	GOOD("got16 ds", ZC_R_PPC64_GOT16_DS, 0x77777, 0, TOCB + 0x20, 100, 0, 0x20, PPC_FIELD_HALF16DS),
	/* GOT16_DS of the offset 0x22 is not. */
	BAD("got16 ds misaligned", ZC_R_PPC64_GOT16_DS, 0, 0, TOCB + 0x22, 0, 0, "multiple of 4"),
	/* GOT16_DS one word above the range: 0x8000. */
	BAD("got16 ds above", ZC_R_PPC64_GOT16_DS, 0, 0, TOCB + 0x8000, 0, 0, "fit"),
	/* GOT16_DS at the bottom of the range: -0x8000. */
	GOOD("got16 ds bottom", ZC_R_PPC64_GOT16_DS, 0, 0, TOCB - 0x8000, 0, 0, NEG(0x8000), PPC_FIELD_HALF16DS),
	/* GOT16_LO_DS of the offset 0x12348000: #lo 0x8000. */
	GOOD("got16 lo ds", ZC_R_PPC64_GOT16_LO_DS, 0x3000, 0, TOCB + 0x12348000U, 0x18000, 0, 0x8000, PPC_FIELD_HALF16DS),
	/* GOT16_LO_DS of the offset -4: #lo 0xFFFC. */
	GOOD("got16 lo ds minus", ZC_R_PPC64_GOT16_LO_DS, 0, 0, TOCB - 4, 0, 0, 0xFFFC, PPC_FIELD_HALF16DS),
	/* GOT16_LO_DS of the offset 0x12348002 is not a multiple of 4. */
	BAD("got16 lo ds misaligned", ZC_R_PPC64_GOT16_LO_DS, 0, 0, TOCB + 0x12348002U, 0, 0, "multiple of 4"),

	/* REL16: S + A - P = 0x10001000 - 0x10000000 = 0x1000. */
	GOOD("rel16 forward", ZC_R_PPC64_REL16, 0x10001000U, 0x10000000U, 0, 0, 0, 0x1000, PPC_FIELD_HALF16),
	/* REL16 backward: 0x1000 - 0x1004 = -4. */
	GOOD("rel16 backward", ZC_R_PPC64_REL16, 0x1000, 0x1004, 0, 0, 0, NEG(4), PPC_FIELD_HALF16),
	/* REL16 with an addend: 0x2000 + 4 - 0x1000 = 0x1004. */
	GOOD("rel16 addend", ZC_R_PPC64_REL16, 0x2000, 0x1000, 0, 4, 0, 0x1004, PPC_FIELD_HALF16),
	/* REL16 at the top of the signed range: 0x7FFF. */
	GOOD("rel16 top", ZC_R_PPC64_REL16, 0x1000 + 0x7FFF, 0x1000, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	/* REL16 one above it: 0x8000. */
	BAD("rel16 above", ZC_R_PPC64_REL16, 0x1000 + 0x8000, 0x1000, 0, 0, 0, "fit"),
	/* REL16 at the bottom of the signed range: -0x8000. */
	GOOD("rel16 bottom", ZC_R_PPC64_REL16, 0x1000, 0x1000 + 0x8000, 0, 0, 0, NEG(0x8000), PPC_FIELD_HALF16),
	/* REL16 one below it: -0x8001. */
	BAD("rel16 below", ZC_R_PPC64_REL16, 0x1000, 0x1000 + 0x8001, 0, 0, 0, "fit"),
	/* REL16_LO, _HI and _HA of the distance 0x12344: #lo 0x2344, #hi 1, #ha 1. */
	GOOD("rel16 lo", ZC_R_PPC64_REL16_LO, 0x10012344U, 0x10000000U, 0, 0, 0, 0x2344, PPC_FIELD_HALF16),
	GOOD("rel16 hi", ZC_R_PPC64_REL16_HI, 0x10012344U, 0x10000000U, 0, 0, 0, 1, PPC_FIELD_HALF16),
	GOOD("rel16 ha", ZC_R_PPC64_REL16_HA, 0x10012344U, 0x10000000U, 0, 0, 0, 1, PPC_FIELD_HALF16),
	/* The distance 0x17FFF: #lo 0x7FFF, #hi 1, #ha 1. */
	GOOD("rel16 lo below carry", ZC_R_PPC64_REL16_LO, 0x10017FFFU, 0x10000000U, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	GOOD("rel16 ha below carry", ZC_R_PPC64_REL16_HA, 0x10017FFFU, 0x10000000U, 0, 0, 0, 1, PPC_FIELD_HALF16),
	/* The distance 0x18000: #lo 0x8000, #hi 1, #ha 2. */
	GOOD("rel16 lo at carry", ZC_R_PPC64_REL16_LO, 0x10018000U, 0x10000000U, 0, 0, 0, 0x8000, PPC_FIELD_HALF16),
	GOOD("rel16 hi at carry", ZC_R_PPC64_REL16_HI, 0x10018000U, 0x10000000U, 0, 0, 0, 1, PPC_FIELD_HALF16),
	GOOD("rel16 ha at carry", ZC_R_PPC64_REL16_HA, 0x10018000U, 0x10000000U, 0, 0, 0, 2, PPC_FIELD_HALF16),
	/* The addend counts: S = P and A = 0x18000 give the distance 0x18000. */
	GOOD("rel16 lo addend", ZC_R_PPC64_REL16_LO, 0x10000000U, 0x10000000U, 0, 0x18000, 0, 0x8000, PPC_FIELD_HALF16),
	GOOD("rel16 hi addend", ZC_R_PPC64_REL16_HI, 0x10000000U, 0x10000000U, 0, 0x18000, 0, 1, PPC_FIELD_HALF16),
	GOOD("rel16 ha addend", ZC_R_PPC64_REL16_HA, 0x10000000U, 0x10000000U, 0, 0x18000, 0, 2, PPC_FIELD_HALF16),
	/* The distance 0xFFFF: #lo 0xFFFF, #hi 0, #ha 1. */
	GOOD("rel16 lo under one", ZC_R_PPC64_REL16_LO, 0x1000FFFFU, 0x10000000U, 0, 0, 0, 0xFFFF, PPC_FIELD_HALF16),
	GOOD("rel16 hi under one", ZC_R_PPC64_REL16_HI, 0x1000FFFFU, 0x10000000U, 0, 0, 0, 0, PPC_FIELD_HALF16),
	GOOD("rel16 ha under one", ZC_R_PPC64_REL16_HA, 0x1000FFFFU, 0x10000000U, 0, 0, 0, 1, PPC_FIELD_HALF16),
	/* The distance -4: #lo 0xFFFC, #hi -1, #ha (-4 + 0x8000) >> 16 = 0. */
	GOOD("rel16 lo backward", ZC_R_PPC64_REL16_LO, 0x1000, 0x1004, 0, 0, 0, 0xFFFC, PPC_FIELD_HALF16),
	GOOD("rel16 hi backward", ZC_R_PPC64_REL16_HI, 0x1000, 0x1004, 0, 0, 0, NEG(1), PPC_FIELD_HALF16),
	GOOD("rel16 ha backward", ZC_R_PPC64_REL16_HA, 0x1000, 0x1004, 0, 0, 0, 0, PPC_FIELD_HALF16),
	/* The distance -0x10004: #lo 0xFFFC, #hi -0x10004 >> 16 = -2, #ha (-0x10004 + 0x8000) >> 16 = -0x8004 >> 16 = -1. */
	GOOD("rel16 lo backward far", ZC_R_PPC64_REL16_LO, 0x1000, 0x1000 + 0x10004, 0, 0, 0, 0xFFFC, PPC_FIELD_HALF16),
	GOOD("rel16 hi backward far", ZC_R_PPC64_REL16_HI, 0x1000, 0x1000 + 0x10004, 0, 0, 0, NEG(2), PPC_FIELD_HALF16),
	GOOD("rel16 ha backward far", ZC_R_PPC64_REL16_HA, 0x1000, 0x1000 + 0x10004, 0, 0, 0, NEG(1), PPC_FIELD_HALF16),
	/* The distance 0x7FFF7FFF: #hi 0x7FFF, #ha 0x7FFF. */
	GOOD("rel16 hi top", ZC_R_PPC64_REL16_HI, 0x7FFF8FFFU, 0x1000, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	GOOD("rel16 ha top", ZC_R_PPC64_REL16_HA, 0x7FFF8FFFU, 0x1000, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	/* The distance 0x7FFF8000: #hi 0x7FFF fits, #ha 0x8000 does not. */
	GOOD("rel16 hi last", ZC_R_PPC64_REL16_HI, 0x7FFF9000U, 0x1000, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	BAD("rel16 ha above", ZC_R_PPC64_REL16_HA, 0x7FFF9000U, 0x1000, 0, 0, 0, "fit"),
	/* The distance 0x80000000: #hi 0x8000 does not fit. */
	BAD("rel16 hi above", ZC_R_PPC64_REL16_HI, 0x80001000U, 0x1000, 0, 0, 0, "fit"),
	/*
	 * The prologue of a function at 0x10000100 that finds its TOC: addis r2,r12,.TOC.-func@ha has its field at
	 * func + 2, so the relocation has P = 0x10000102 and the addend 2: S + A - P = 0x10018000 + 2 - 0x10000102 =
	 * 0x17F00, whose #ha is (0x17F00 + 0x8000) >> 16 = 1.  The addi that follows has its field at func + 6 and the
	 * addend 6, the same distance, whose #lo is 0x7F00.
	 */
	GOOD("rel16 toc prologue ha", ZC_R_PPC64_REL16_HA, TOCB, 0x10000102U, 0, 2, 0, 1, PPC_FIELD_HALF16),
	GOOD("rel16 toc prologue lo", ZC_R_PPC64_REL16_LO, TOCB, 0x10000106U, 0, 6, 0, 0x7F00, PPC_FIELD_HALF16),

	/* ADDR16_LO, _HI and _HA of 0x12348000: #lo 0x8000, #hi 0x1234, #ha 0x1235. */
	GOOD("addr16 lo", ZC_R_PPC64_ADDR16_LO, 0x12348000U, 0, 0, 0, 0, 0x8000, PPC_FIELD_HALF16),
	GOOD("addr16 hi", ZC_R_PPC64_ADDR16_HI, 0x12348000U, 0, 0, 0, 0, 0x1234, PPC_FIELD_HALF16),
	GOOD("addr16 ha", ZC_R_PPC64_ADDR16_HA, 0x12348000U, 0, 0, 0, 0, 0x1235, PPC_FIELD_HALF16),
	/* Just below the carry: 0x12347FFF has #lo 0x7FFF, #hi and #ha 0x1234. */
	GOOD("addr16 lo below carry", ZC_R_PPC64_ADDR16_LO, 0x12347FFFU, 0, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	GOOD("addr16 hi below carry", ZC_R_PPC64_ADDR16_HI, 0x12347FFFU, 0, 0, 0, 0, 0x1234, PPC_FIELD_HALF16),
	GOOD("addr16 ha below carry", ZC_R_PPC64_ADDR16_HA, 0x12347FFFU, 0, 0, 0, 0, 0x1234, PPC_FIELD_HALF16),
	/* The carry built from the addend: 0 + 0x8000 gives #lo 0x8000, #hi 0, #ha 1. */
	GOOD("addr16 lo addend", ZC_R_PPC64_ADDR16_LO, 0, 0, 0, 0x8000, 0, 0x8000, PPC_FIELD_HALF16),
	GOOD("addr16 ha addend", ZC_R_PPC64_ADDR16_HA, 0, 0, 0, 0x8000, 0, 1, PPC_FIELD_HALF16),
	/* A negative addend: 0x20000 - 1 = 0x1FFFF has #lo 0xFFFF, #hi 1, #ha (0x1FFFF + 0x8000) >> 16 = 2. */
	GOOD("addr16 lo negative addend", ZC_R_PPC64_ADDR16_LO, 0x20000, 0, 0, -1, 0, 0xFFFF, PPC_FIELD_HALF16),
	GOOD("addr16 hi negative addend", ZC_R_PPC64_ADDR16_HI, 0x20000, 0, 0, -1, 0, 1, PPC_FIELD_HALF16),
	GOOD("addr16 ha negative addend", ZC_R_PPC64_ADDR16_HA, 0x20000, 0, 0, -1, 0, 2, PPC_FIELD_HALF16),
	/* A negative address -0x8000: #lo 0x8000, #hi -1, #ha 0. */
	GOOD("addr16 lo negative", ZC_R_PPC64_ADDR16_LO, NEG(0x8000), 0, 0, 0, 0, 0x8000, PPC_FIELD_HALF16),
	GOOD("addr16 hi negative", ZC_R_PPC64_ADDR16_HI, NEG(0x8000), 0, 0, 0, 0, NEG(1), PPC_FIELD_HALF16),
	GOOD("addr16 ha negative", ZC_R_PPC64_ADDR16_HA, NEG(0x8000), 0, 0, 0, 0, 0, PPC_FIELD_HALF16),
	/* 0x7FFF7FFF: #hi and #ha 0x7FFF. */
	GOOD("addr16 ha top", ZC_R_PPC64_ADDR16_HA, 0x7FFF7FFFU, 0, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	/* 0x7FFF8000: #hi 0x7FFF fits, #ha 0x8000 does not. */
	GOOD("addr16 hi last", ZC_R_PPC64_ADDR16_HI, 0x7FFF8000U, 0, 0, 0, 0, 0x7FFF, PPC_FIELD_HALF16),
	BAD("addr16 ha above", ZC_R_PPC64_ADDR16_HA, 0x7FFF8000U, 0, 0, 0, 0, "fit"),
	/* 0xFFFF8000, a 32-bit address with the top bit set, has #hi 0xFFFF in 64 bits, which a sign-extending lis cannot make. */
	GOOD("addr16 lo high half", ZC_R_PPC64_ADDR16_LO, 0xFFFF8000U, 0, 0, 0, 0, 0x8000, PPC_FIELD_HALF16),
	BAD("addr16 hi high half", ZC_R_PPC64_ADDR16_HI, 0xFFFF8000U, 0, 0, 0, 0, "fit"),
	BAD("addr16 ha high half", ZC_R_PPC64_ADDR16_HA, 0xFFFF8000U, 0, 0, 0, 0, "fit"),
	/* 0x100002000 has #hi 0x10000. */
	BAD("addr16 hi far", ZC_R_PPC64_ADDR16_HI, Q(1, 0x2000), 0, 0, 0, 0, "fit"),

	/* HIGHER, HIGHERA, HIGHEST and HIGHESTA of 0x123456789ABCDEF0: #higher 0x5678, #highera 0x5678, #highest 0x1234, #highesta 0x1234. */
	GOOD("addr16 higher", ZC_R_PPC64_ADDR16_HIGHER, Q(0x12345678U, 0x9ABCDEF0U), 0, 0, 0, 0, 0x5678, PPC_FIELD_HALF16),
	GOOD("addr16 highera", ZC_R_PPC64_ADDR16_HIGHERA, Q(0x12345678U, 0x9ABCDEF0U), 0, 0, 0, 0, 0x5678, PPC_FIELD_HALF16),
	GOOD("addr16 highest", ZC_R_PPC64_ADDR16_HIGHEST, Q(0x12345678U, 0x9ABCDEF0U), 0, 0, 0, 0, 0x1234, PPC_FIELD_HALF16),
	GOOD("addr16 highesta", ZC_R_PPC64_ADDR16_HIGHESTA, Q(0x12345678U, 0x9ABCDEF0U), 0, 0, 0, 0, 0x1234, PPC_FIELD_HALF16),
	/* The same address, the low half: #lo 0xDEF0 (its #hi would not fit a signed halfword and is not asked for). */
	GOOD("addr16 lo wide", ZC_R_PPC64_ADDR16_LO, Q(0x12345678U, 0x9ABCDEF0U), 0, 0, 0, 0, 0xDEF0, PPC_FIELD_HALF16),
	/* 0xFFFF8000: #higher 0, and adding 0x8000 gives 0x100000000, so #highera is 1. */
	GOOD("addr16 higher carry", ZC_R_PPC64_ADDR16_HIGHER, Q(0, 0xFFFF8000U), 0, 0, 0, 0, 0, PPC_FIELD_HALF16),
	GOOD("addr16 highera carry", ZC_R_PPC64_ADDR16_HIGHERA, Q(0, 0xFFFF8000U), 0, 0, 0, 0, 1, PPC_FIELD_HALF16),
	/* 0xFFFF7FFF: adding 0x8000 gives 0xFFFFFFFF, no carry, #highera 0. */
	GOOD("addr16 highera no carry", ZC_R_PPC64_ADDR16_HIGHERA, Q(0, 0xFFFF7FFFU), 0, 0, 0, 0, 0, PPC_FIELD_HALF16),
	/* 0x1234FFFFFFFF8000: #higher 0xFFFF, #highest 0x1234; adding 0x8000 gives 0x1235000000000000: #highera 0, #highesta 0x1235. */
	GOOD("addr16 higher wide", ZC_R_PPC64_ADDR16_HIGHER, Q(0x1234FFFFU, 0xFFFF8000U), 0, 0, 0, 0, 0xFFFF, PPC_FIELD_HALF16),
	GOOD("addr16 highera wide", ZC_R_PPC64_ADDR16_HIGHERA, Q(0x1234FFFFU, 0xFFFF8000U), 0, 0, 0, 0, 0, PPC_FIELD_HALF16),
	GOOD("addr16 highest wide", ZC_R_PPC64_ADDR16_HIGHEST, Q(0x1234FFFFU, 0xFFFF8000U), 0, 0, 0, 0, 0x1234, PPC_FIELD_HALF16),
	GOOD("addr16 highesta wide", ZC_R_PPC64_ADDR16_HIGHESTA, Q(0x1234FFFFU, 0xFFFF8000U), 0, 0, 0, 0, 0x1235, PPC_FIELD_HALF16),
	/* 0xFFFFFFFFFFFF8000: adding 0x8000 wraps to 0, so #highera 0 and #highesta 0; #higher and #highest are 0xFFFF. */
	GOOD("addr16 highest all ones", ZC_R_PPC64_ADDR16_HIGHEST, Q(0xFFFFFFFFU, 0xFFFF8000U), 0, 0, 0, 0, 0xFFFF, PPC_FIELD_HALF16),
	GOOD("addr16 highesta all ones", ZC_R_PPC64_ADDR16_HIGHESTA, Q(0xFFFFFFFFU, 0xFFFF8000U), 0, 0, 0, 0, 0, PPC_FIELD_HALF16),
	GOOD("addr16 highera all ones", ZC_R_PPC64_ADDR16_HIGHERA, Q(0xFFFFFFFFU, 0xFFFF8000U), 0, 0, 0, 0, 0, PPC_FIELD_HALF16),
	/* The addend counts: S = 1 << 48 and A = -1 give 0x0000FFFFFFFFFFFF, whose #higher is 0xFFFF and #highest 0; adding 0x8000 gives 0x0001000000007FFF, so #highera is 0 and #highesta is 1. */
	GOOD("addr16 higher addend", ZC_R_PPC64_ADDR16_HIGHER, Q(0x10000U, 0), 0, 0, -1, 0, 0xFFFF, PPC_FIELD_HALF16),
	GOOD("addr16 highera addend", ZC_R_PPC64_ADDR16_HIGHERA, Q(0x10000U, 0), 0, 0, -1, 0, 0, PPC_FIELD_HALF16),
	GOOD("addr16 highest addend", ZC_R_PPC64_ADDR16_HIGHEST, Q(0x10000U, 0), 0, 0, -1, 0, 0, PPC_FIELD_HALF16),
	GOOD("addr16 highesta addend", ZC_R_PPC64_ADDR16_HIGHESTA, Q(0x10000U, 0), 0, 0, -1, 0, 1, PPC_FIELD_HALF16),
	/* A positive addend that carries: 0xFFFF0000 + 0x8000 = 0xFFFF8000, and adding 0x8000 again reaches 0x100000000, so #highera is 1 (the subtraction would give 0). */
	GOOD("addr16 highera carry addend", ZC_R_PPC64_ADDR16_HIGHERA, Q(0, 0xFFFF0000U), 0, 0, 0x8000, 0, 1, PPC_FIELD_HALF16),
	/* The same one level up: 0x0000FFFFFFFF0000 + 0x8000 = 0x0000FFFFFFFF8000, and adding 0x8000 reaches 0x1000000000000, so #highesta is 1. */
	GOOD("addr16 highesta carry addend", ZC_R_PPC64_ADDR16_HIGHESTA, Q(0xFFFFU, 0xFFFF0000U), 0, 0, 0x8000, 0, 1, PPC_FIELD_HALF16)
};

/*
 * The relocation types of the thread-local storage ABI, whose values this arithmetic does not compute.
 */
static const uint32_t tls_types[] = {
	ZC_R_PPC64_TLS, ZC_R_PPC64_DTPMOD64, ZC_R_PPC64_TPREL16, ZC_R_PPC64_TPREL16_LO, ZC_R_PPC64_TPREL16_HI,
	ZC_R_PPC64_TPREL16_HA, ZC_R_PPC64_TPREL64, ZC_R_PPC64_DTPREL16, ZC_R_PPC64_DTPREL16_HA, ZC_R_PPC64_DTPREL64,
	ZC_R_PPC64_GOT_TLSGD16, ZC_R_PPC64_GOT_TLSGD16_HA, ZC_R_PPC64_GOT_TLSLD16, ZC_R_PPC64_GOT_TLSLD16_HA,
	ZC_R_PPC64_GOT_TPREL16_DS, ZC_R_PPC64_GOT_TPREL16_HA, ZC_R_PPC64_GOT_DTPREL16_DS, ZC_R_PPC64_GOT_DTPREL16_HA,
	ZC_R_PPC64_TPREL16_DS, ZC_R_PPC64_TPREL16_HIGHESTA, ZC_R_PPC64_DTPREL16_DS, ZC_R_PPC64_DTPREL16_HIGHESTA,
	ZC_R_PPC64_TLSGD, ZC_R_PPC64_TLSLD, ZC_R_PPC64_TPREL16_HIGH, ZC_R_PPC64_TPREL16_HIGHA, ZC_R_PPC64_DTPREL16_HIGH,
	ZC_R_PPC64_DTPREL16_HIGHA
};

/*
 * The relocation types that a dynamic linker writes into a loaded image and a static link never sees.
 */
static const uint32_t dynamic_types[] = {
	ZC_R_PPC64_COPY, ZC_R_PPC64_GLOB_DAT, ZC_R_PPC64_JMP_SLOT, ZC_R_PPC64_RELATIVE, ZC_R_PPC64_IRELATIVE
};

/*
 * The types of Table 3.2 that this arithmetic does not handle (the absolute branches, the unaligned and the
 * section-offset and PLT forms, the unrelated markers and the newer instruction forms), and numbers that are no
 * type at all.
 */
static const uint32_t unknown_types[] = {
	ZC_R_PPC64_ADDR24, ZC_R_PPC64_ADDR16, ZC_R_PPC64_ADDR14, ZC_R_PPC64_UADDR32, ZC_R_PPC64_UADDR16,
	ZC_R_PPC64_PLT32, ZC_R_PPC64_PLTREL32, ZC_R_PPC64_PLT16_LO, ZC_R_PPC64_PLT16_HI, ZC_R_PPC64_PLT16_HA,
	ZC_R_PPC64_SECTOFF, ZC_R_PPC64_SECTOFF_LO, ZC_R_PPC64_SECTOFF_HI, ZC_R_PPC64_SECTOFF_HA, ZC_R_PPC64_REL30,
	ZC_R_PPC64_UADDR64, ZC_R_PPC64_PLT64, ZC_R_PPC64_PLTREL64, ZC_R_PPC64_PLTGOT16, ZC_R_PPC64_PLTGOT16_LO,
	ZC_R_PPC64_PLTGOT16_HI, ZC_R_PPC64_PLTGOT16_HA, ZC_R_PPC64_ADDR16_DS, ZC_R_PPC64_ADDR16_LO_DS,
	ZC_R_PPC64_PLT16_LO_DS, ZC_R_PPC64_SECTOFF_DS, ZC_R_PPC64_SECTOFF_LO_DS, ZC_R_PPC64_PLTGOT16_DS,
	ZC_R_PPC64_PLTGOT16_LO_DS, ZC_R_PPC64_TOCSAVE, ZC_R_PPC64_ADDR16_HIGH, ZC_R_PPC64_ADDR16_HIGHA,
	ZC_R_PPC64_REL24_NOTOC, ZC_R_PPC64_ADDR64_LOCAL, ZC_R_PPC64_ENTRY, ZC_R_PPC64_PLTSEQ, ZC_R_PPC64_PLTCALL,
	ZC_R_PPC64_D34, ZC_R_PPC64_PCREL34, ZC_R_PPC64_REL16_HIGH, ZC_R_PPC64_REL16_HIGHA, ZC_R_PPC64_REL16_HIGHEST,
	ZC_R_PPC64_REL16DX_HA,
	8, 9, 12, 13, 18, 23, 32, 247, 253, 255, 256, 0xFFFFFFFFU
};

/* Sets the four bytes of a word. */
static void set_bytes(unsigned char *word, unsigned first, unsigned second, unsigned third, unsigned fourth);

/* Builds the input of a case. */
static void build_input(const struct reloc_case *one, struct ppc_reloc_input *input);

/* Checks every case of a table. */
static void check_table(const struct reloc_case *table, size_t count);

/* Checks that one type is refused with a message that contains text. */
static void check_refused_type(uint32_t type, const char *text);

/*
 * Sets the four bytes of a word.
 */
static void
set_bytes(
	unsigned char *word,
	unsigned first,
	unsigned second,
	unsigned third,
	unsigned fourth)
{
	/* Stores the bytes in memory order, the order a big endian word has. */
	word[0] = (unsigned char)first;
	word[1] = (unsigned char)second;
	word[2] = (unsigned char)third;
	word[3] = (unsigned char)fourth;
}

/*
 * Builds the input of a case.
 */
static void
build_input(
	const struct reloc_case *one,
	struct ppc_reloc_input *input)
{
	/* Fills every field, so a field the case does not name is not left undefined. */
	memset(input, 0, sizeof(*input));
	input->type = one->type;
	input->S = one->S;
	input->P = one->P;
	input->TOC = TOCB;
	input->G = one->G;
	input->A = one->A;
	input->local_entry_offset = one->local;
	input->is_static = 1;
}

/*
 * Checks every case of a table.
 */
static void
check_table(
	const struct reloc_case *table,
	size_t count)
{
	struct ppc_reloc_input input;
	uint64_t value;
	enum ppc_field field;
	const char *message;
	int result;
	size_t index;
	unsigned long before;

	/* Runs each case and compares the return code, the value, the field and the message. */
	for (index = 0; index < count; index++) {
		before = check_failures;

		/* Computes it from outputs that are not the answer, so that an untouched output is seen. */
		build_input(&table[index], &input);
		value = 0xDEADBEEFU;
		field = PPC_FIELD_LOW14;
		message = (const char *)&input;
		result = p64_reloc_compute(&input, &value, &field, &message);

		CHECK_I64(result, table[index].ok);
		CHECK_U64(value, table[index].value);
		CHECK_I64(field, table[index].field);

		/* Expects no message for an answer and a message that says why for a refusal. */
		if (table[index].ok == 0) {
			CHECK(message == NULL);
		} else {
			CHECK(message != NULL && message[0] != '\0');
			if (message != NULL && table[index].text != NULL)
				CHECK(strstr(message, table[index].text) != NULL);
		}

		/* Names the case that failed. */
		if (check_failures != before)
			printf("  in case \"%s\"\n", table[index].name);
	}
}

/*
 * Checks that one type is refused with a message that contains text.
 */
static void
check_refused_type(
	uint32_t type,
	const char *text)
{
	struct ppc_reloc_input input;
	uint64_t value;
	enum ppc_field field;
	const char *message;
	int result;
	unsigned long before;

	/* Builds an input of the type whose other fields would give a nonzero answer. */
	memset(&input, 0, sizeof(input));
	input.type = type;
	input.S = 0x1000;
	input.P = 0x2000;
	input.TOC = TOCB;
	input.G = TOCB + 0x10;
	input.A = 4;
	input.is_static = 1;

	/* Computes it from outputs that are not the answer. */
	before = check_failures;
	value = 0xDEADBEEFU;
	field = PPC_FIELD_LOW14;
	message = NULL;
	result = p64_reloc_compute(&input, &value, &field, &message);

	/* Expects the refusal, an empty answer and a message that says why. */
	CHECK_I64(result, -1);
	CHECK_U64(value, 0);
	CHECK_I64(field, PPC_FIELD_NONE);
	CHECK(message != NULL);
	if (message != NULL)
		CHECK(strstr(message, text) != NULL);

	/* Names the type that failed. */
	if (check_failures != before)
		printf("  in type %lu\n", (unsigned long)type);
}

/*
 * Checks the values of every type that has a formula, and the ranges of the narrow fields.
 */
static void
test_reloc_values(void)
{
	/* Checks each row of the table of cases. */
	check_table(value_cases, ZC_COUNTOF(value_cases));
}

/*
 * Checks the thread-local, dynamic-only and unknown types.
 */
static void
test_reloc_refused_types(void)
{
	size_t index;

	/* Refuses the thread-local types. */
	for (index = 0; index < ZC_COUNTOF(tls_types); index++)
		check_refused_type(tls_types[index], "thread-local");

	/* Refuses the types only a dynamic linker writes. */
	for (index = 0; index < ZC_COUNTOF(dynamic_types); index++)
		check_refused_type(dynamic_types[index], "dynamic linker");

	/* Refuses the types that are not handled. */
	for (index = 0; index < ZC_COUNTOF(unknown_types); index++)
		check_refused_type(unknown_types[index], "not handled");
}

/*
 * Checks that the message is optional.
 */
static void
test_reloc_no_message(void)
{
	struct ppc_reloc_input input;
	uint64_t value;
	enum ppc_field field;

	/* Builds an unknown type. */
	memset(&input, 0, sizeof(input));
	input.type = 200;
	input.TOC = TOCB;

	/* Refuses it without a place for the message. */
	CHECK_I64(p64_reloc_compute(&input, &value, &field, NULL), -1);

	/* Refuses a thread-local type and a dynamic-only type without one. */
	input.type = ZC_R_PPC64_TPREL16;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, NULL), -1);
	input.type = ZC_R_PPC64_GLOB_DAT;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, NULL), -1);

	/* Refuses a 16-bit value out of range, a DS value that is misaligned and a word32 that is too large without one. */
	input.type = ZC_R_PPC64_TOC16;
	input.A = 0x8000;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, NULL), -1);
	input.type = ZC_R_PPC64_TOC16_DS;
	input.A = 2;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, NULL), -1);
	input.type = ZC_R_PPC64_ADDR32;
	input.S = Q(1, 0);
	input.A = 0;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, NULL), -1);

	/* Refuses a misaligned and a far branch without one. */
	input.type = ZC_R_PPC64_REL24;
	input.S = 0;
	input.A = 2;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, NULL), -1);
	input.A = 0x2000000;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, NULL), -1);

	/* Answers an ordinary value without a place for the message. */
	input.type = ZC_R_PPC64_ADDR16_LO;
	input.A = 0x1234;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, NULL), 0);
	CHECK_U64(value, 0x1234);
	CHECK_I64(field, PPC_FIELD_HALF16);
}

/*
 * Checks the types that read the TOC base with a base whose low half is not 0x8000, so that a sum with the base
 * differs from the difference with it in the low half, and with a base past 32 bits.
 *
 * The base is 0x12345678.  S = 0x12349000 is 0x3988 above it (0x9000 - 0x5678), so TOC16_LO is 0x3988 and, with the
 * addend 0x10, TOC16_LO_DS is 0x3998 (a multiple of 4).  A GOT slot at 0x12349000 is also 0x3988 above it.  The
 * base 0x123456789ABC0000 given whole is the value of TOC with the addend 0x10: 0x123456789ABC0010.
 */
static void
test_reloc_other_toc(void)
{
	struct ppc_reloc_input input;
	uint64_t value;
	enum ppc_field field;
	const char *message;

	memset(&input, 0, sizeof(input));
	input.TOC = 0x12345678U;
	input.S = 0x12349000U;
	input.G = 0x12349000U;
	input.is_static = 1;

	/* TOC16_LO and GOT16_LO of 0x3988. */
	input.type = ZC_R_PPC64_TOC16_LO;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_U64(value, 0x3988);
	input.type = ZC_R_PPC64_GOT16_LO;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_U64(value, 0x3988);

	/* TOC16_LO_DS with the addend 0x10: 0x3998; GOT16_LO_DS of the slot: 0x3988. */
	input.type = ZC_R_PPC64_TOC16_LO_DS;
	input.A = 0x10;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_U64(value, 0x3998);
	CHECK_I64(field, PPC_FIELD_HALF16DS);
	input.type = ZC_R_PPC64_GOT16_LO_DS;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_U64(value, 0x3988);
	CHECK_I64(field, PPC_FIELD_HALF16DS);

	/* HIGHESTA of 0x0000FFFFFFFF0000 + 0x8000 with a zero base: adding 0x8000 again reaches 0x1000000000000, so 1. */
	input.type = ZC_R_PPC64_ADDR16_HIGHESTA;
	input.TOC = 0;
	input.S = Q(0xFFFFU, 0xFFFF0000U);
	input.A = 0x8000;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_U64(value, 1);

	/* TOC with a base past 32 bits and the addend 0x10. */
	input.A = 0x10;
	input.type = ZC_R_PPC64_TOC;
	input.TOC = Q(0x12345678U, 0x9ABC0000U);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_U64(value, Q(0x12345678U, 0x9ABC0010U));
	CHECK_I64(field, PPC_FIELD_DWORD64);
}

/*
 * Checks that the answers go into the field of an instruction the way ppc_field_put writes them.
 *
 * The words are worked out by hand.  bl is opcode 18 with LK set: 0x48000001.  The LI field is bits 6..29 of the
 * word, so a distance d (a multiple of 4) adds d & 0x03FFFFFC.  addis RT,RA,0 is 15 << 26 | RT << 21 | RA << 16 and
 * addi is 14 << 26 | RT << 21 | RA << 16; the half16 field is the low half of the word, which is the halfword at
 * offset 2 that ppc_field_put is given.  ld is opcode 58 (0xE8000000) with the DS field in bits 16..29 and the
 * extended opcode in the low two bits (0 for ld, 2 for lwa).  bc 12,2,0 is 0x41820000 and its BD field is bits
 * 16..29.
 */
static void
test_reloc_into_fields(void)
{
	struct ppc_reloc_input input;
	unsigned char place[8];
	unsigned char expected[8];
	uint64_t value;
	enum ppc_field field;
	const char *message;

	/* A bl forward by 0x1000 bytes: 0x48000001 + 0x1000 = 0x48001001. */
	memset(&input, 0, sizeof(input));
	input.type = ZC_R_PPC64_REL24;
	input.S = 0x10001000U;
	input.P = 0x10000000U;
	set_bytes(place, 0x48, 0x00, 0x00, 0x01);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0x48, 0x00, 0x10, 0x01);
	CHECK_MEM(place, expected, 4);

	/* A bl backward by 0x1000 bytes: -0x1000 & 0x03FFFFFC = 0x03FFF000, so the word is 0x4BFFF001. */
	input.S = 0x10000000U;
	input.P = 0x10001000U;
	set_bytes(place, 0x48, 0x00, 0x00, 0x01);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0x4B, 0xFF, 0xF0, 0x01);
	CHECK_MEM(place, expected, 4);

	/* A bl to a function whose local entry is 8 bytes in: 0x1008 added to 0x48000001 is 0x48001009. */
	input.S = 0x10001000U;
	input.P = 0x10000000U;
	input.local_entry_offset = 8;
	set_bytes(place, 0x48, 0x00, 0x00, 0x01);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0x48, 0x00, 0x10, 0x09);
	CHECK_MEM(place, expected, 4);
	input.local_entry_offset = 0;

	/* A bc forward by 0x40 bytes: 0x41820000 + 0x40 = 0x41820040. */
	input.type = ZC_R_PPC64_REL14;
	input.S = 0x10000040U;
	input.P = 0x10000000U;
	set_bytes(place, 0x41, 0x82, 0x00, 0x00);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0x41, 0x82, 0x00, 0x40);
	CHECK_MEM(place, expected, 4);

	/* addis r3,r2,sym@toc@ha (0x3C620000) with the offset 0x12348000 gives 0x1235: the word is 0x3C621235. */
	input.type = ZC_R_PPC64_TOC16_HA;
	input.TOC = TOCB;
	input.S = TOCB + 0x12348000U;
	input.P = 0;
	set_bytes(place, 0x3C, 0x62, 0x00, 0x00);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place + 2, field, value, &message), 0);
	set_bytes(expected, 0x3C, 0x62, 0x12, 0x35);
	CHECK_MEM(place, expected, 4);

	/* addi r3,r3,sym@toc@l (0x38630000) with the same offset gives 0x8000: the word is 0x38638000. */
	input.type = ZC_R_PPC64_TOC16_LO;
	set_bytes(place, 0x38, 0x63, 0x00, 0x00);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place + 2, field, value, &message), 0);
	set_bytes(expected, 0x38, 0x63, 0x80, 0x00);
	CHECK_MEM(place, expected, 4);

	/* ld r3,sym@toc@l(r3) (0xE8630000) with the offset 0x12348004 gives the DS field 0x8004: the word is 0xE8638004. */
	input.type = ZC_R_PPC64_TOC16_LO_DS;
	input.S = TOCB + 0x12348004U;
	set_bytes(place, 0xE8, 0x63, 0x00, 0x00);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place + 2, field, value, &message), 0);
	set_bytes(expected, 0xE8, 0x63, 0x80, 0x04);
	CHECK_MEM(place, expected, 4);

	/* lwa r3,sym@toc@l(r3) (0xE8630002) keeps its extended opcode 2: the word is 0xE8638006. */
	set_bytes(place, 0xE8, 0x63, 0x00, 0x02);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place + 2, field, value, &message), 0);
	set_bytes(expected, 0xE8, 0x63, 0x80, 0x06);
	CHECK_MEM(place, expected, 4);

	/* ld r3,sym@got@l(r3) with the slot 0x20 from the TOC base: the DS field 0x20, the word is 0xE8630020. */
	input.type = ZC_R_PPC64_GOT16_LO_DS;
	input.G = TOCB + 0x20;
	set_bytes(place, 0xE8, 0x63, 0x00, 0x00);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place + 2, field, value, &message), 0);
	set_bytes(expected, 0xE8, 0x63, 0x00, 0x20);
	CHECK_MEM(place, expected, 4);

	/* ld r3,-8(r2) by TOC16_DS of -8: -8 & 0xFFFC = 0xFFF8, the word is 0xE862FFF8. */
	input.type = ZC_R_PPC64_TOC16_DS;
	input.S = TOCB - 8;
	set_bytes(place, 0xE8, 0x62, 0x00, 0x00);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place + 2, field, value, &message), 0);
	set_bytes(expected, 0xE8, 0x62, 0xFF, 0xF8);
	CHECK_MEM(place, expected, 4);

	/* The prologue of a function at 0x10000100: addis r2,r12,.TOC.-func@ha (0x3C4C0000) gets 1, addi r2,r2,.TOC.-func@l (0x38420000) gets 0x7F00. */
	input.type = ZC_R_PPC64_REL16_HA;
	input.S = TOCB;
	input.P = 0x10000102U;
	input.A = 2;
	set_bytes(place, 0x3C, 0x4C, 0x00, 0x00);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place + 2, field, value, &message), 0);
	set_bytes(expected, 0x3C, 0x4C, 0x00, 0x01);
	CHECK_MEM(place, expected, 4);
	input.type = ZC_R_PPC64_REL16_LO;
	input.P = 0x10000106U;
	input.A = 6;
	set_bytes(place, 0x38, 0x42, 0x00, 0x00);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place + 2, field, value, &message), 0);
	set_bytes(expected, 0x38, 0x42, 0x7F, 0x00);
	CHECK_MEM(place, expected, 4);

	/* lis r3,sym@highest (0x3C600000) of 0x123456789ABCDEF0 gives 0x1234: the word is 0x3C601234. */
	input.type = ZC_R_PPC64_ADDR16_HIGHEST;
	input.S = Q(0x12345678U, 0x9ABCDEF0U);
	input.A = 0;
	set_bytes(place, 0x3C, 0x60, 0x00, 0x00);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place + 2, field, value, &message), 0);
	set_bytes(expected, 0x3C, 0x60, 0x12, 0x34);
	CHECK_MEM(place, expected, 4);

	/* The word32 of ADDR32 0x10000010: the bytes 10 00 00 10 in big endian order. */
	input.type = ZC_R_PPC64_ADDR32;
	input.S = 0x10000010U;
	memset(place, 0xAA, 8);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0x10, 0x00, 0x00, 0x10);
	CHECK_MEM(place, expected, 4);

	/* The word32 of REL32 backward by 0x1000 is 0xFFFFF000: the bytes FF FF F0 00. */
	input.type = ZC_R_PPC64_REL32;
	input.S = 0x1000;
	input.P = 0x2000;
	input.A = 0;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0xFF, 0xFF, 0xF0, 0x00);
	CHECK_MEM(place, expected, 4);

	/* The doubleword of ADDR64 0x1122334455667788: the bytes 11 22 33 44 55 66 77 88. */
	input.type = ZC_R_PPC64_ADDR64;
	input.S = Q(0x11223344U, 0x55667788U);
	memset(place, 0xAA, 8);
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0x11, 0x22, 0x33, 0x44);
	set_bytes(expected + 4, 0x55, 0x66, 0x77, 0x88);
	CHECK_MEM(place, expected, 8);

	/* The doubleword of REL64 backward by 0x1000 is 0xFFFFFFFFFFFFF000: the bytes FF FF FF FF FF FF F0 00. */
	input.type = ZC_R_PPC64_REL64;
	input.S = 0x1000;
	input.P = 0x2000;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0xFF, 0xFF, 0xFF, 0xFF);
	set_bytes(expected + 4, 0xFF, 0xFF, 0xF0, 0x00);
	CHECK_MEM(place, expected, 8);

	/* The doubleword of TOC is the TOC base 0x10018000: the bytes 00 00 00 00 10 01 80 00. */
	input.type = ZC_R_PPC64_TOC;
	input.A = 0;
	CHECK_I64(p64_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0x00, 0x00, 0x00, 0x00);
	set_bytes(expected + 4, 0x10, 0x01, 0x80, 0x00);
	CHECK_MEM(place, expected, 8);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_reloc_values();
	test_reloc_refused_types();
	test_reloc_no_message();
	test_reloc_other_toc();
	test_reloc_into_fields();

	/* Reports the counts. */
	status = check_report("test_p64_reloc");
	return status;
}
