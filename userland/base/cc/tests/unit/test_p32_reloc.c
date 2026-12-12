/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the 32-bit PowerPC relocation arithmetic against values worked out by hand from the table of the
 * ABI supplement.
 *
 * The formulas are those of [PPC32ABI] 4.13.5 Table 4-9 (S + A, #lo, #hi and #ha of it, (S + A - P) >> 2 for the
 * branches, S + A - P, G, and the REL16 forms of the Secure-PLT ABI), with #lo(x) = x & 0xffff, #hi(x) = (x >> 16)
 * & 0xffff and #ha(x) = ((x >> 16) + ((x & 0x8000) ? 1 : 0)) & 0xffff of 4.13.4, and "+" and "-" taken as 32-bit
 * modulus arithmetic.  A type with an asterisk in the table fails when the value does not fit.  Each row of a table
 * of cases says how its value follows from the inputs, in hexadecimal.  A negative value is written as a signed
 * 64-bit number, the form ppc_field_put reads.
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
 * The inputs are the fields of struct ppc_reloc_input; ok is 0 when the computation succeeds (then value and field
 * are expected) and -1 when it is refused (then the value is expected to be 0, the field PPC_FIELD_NONE and a
 * message that contains text).
 */
struct reloc_case {
	const char *name;
	uint32_t type;
	uint64_t S, P, GOT, G;
	int64_t A;
	int is_static;
	int ok;
	uint64_t value;
	enum ppc_field field;
	const char *text;
};

/* The 64-bit patterns of a few negative values, so the rows read like the arithmetic. */
#define NEG(n)	((uint64_t)(-(int64_t)(n)))

/*
 * The cases whose answer is a value, in the order of the table of the ABI supplement.
 */
static const struct reloc_case value_cases[] = {
	/* NONE writes nothing. */
	{ "none", ZC_R_PPC_NONE, 0x1000, 0x2000, 0x3000, 0x4000, 7, 1, 0, 0, PPC_FIELD_NONE, NULL },

	/* ADDR32: S + A = 0x10000000 + 0x10. */
	{ "addr32 positive", ZC_R_PPC_ADDR32, 0x10000000U, 0, 0, 0, 0x10, 1, 0, 0x10000010U, PPC_FIELD_WORD32, NULL },
	/* ADDR32 with a negative addend: 0x1000 - 4 = 0xFFC. */
	{ "addr32 negative addend", ZC_R_PPC_ADDR32, 0x1000, 0, 0, 0, -4, 1, 0, 0xFFC, PPC_FIELD_WORD32, NULL },
	/* ADDR32 past the top of the 32-bit space: 0xFFFFFFF0 + 0x20 = 0x100000010, which is 0x10 modulo 2^32. */
	{ "addr32 wraps above", ZC_R_PPC_ADDR32, 0xFFFFFFF0U, 0, 0, 0, 0x20, 1, 0, 0x10, PPC_FIELD_WORD32, NULL },
	/* ADDR32 below zero: 0 - 1 is 0xFFFFFFFF modulo 2^32. */
	{ "addr32 wraps below", ZC_R_PPC_ADDR32, 0, 0, 0, 0, -1, 1, 0, 0xFFFFFFFFU, PPC_FIELD_WORD32, NULL },
	/* ADDR32 of a symbol past 32 bits: 0x100000005 + 0 is 5 modulo 2^32. */
	{ "addr32 high bits dropped", ZC_R_PPC_ADDR32, ((uint64_t)1 << 32) + 5, 0, 0, 0, 0, 1, 0, 5, PPC_FIELD_WORD32, NULL },

	/* ADDR16 at the top of the signed range: 0x7FFF is 32767. */
	{ "addr16 top", ZC_R_PPC_ADDR16, 0x7FFF, 0, 0, 0, 0, 1, 0, 0x7FFF, PPC_FIELD_HALF16, NULL },
	/* ADDR16 at the bottom of the signed range: 0xFFFF8000 is -32768. */
	{ "addr16 bottom", ZC_R_PPC_ADDR16, 0xFFFF8000U, 0, 0, 0, 0, 1, 0, NEG(0x8000), PPC_FIELD_HALF16, NULL },
	/* ADDR16 of a small negative: 0x1000 - 0x1001 = -1. */
	{ "addr16 minus one", ZC_R_PPC_ADDR16, 0x1000, 0, 0, 0, -0x1001, 1, 0, NEG(1), PPC_FIELD_HALF16, NULL },
	/* ADDR16 one above the signed range: 0x8000 is 32768. */
	{ "addr16 above", ZC_R_PPC_ADDR16, 0x8000, 0, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "fit" },
	/* ADDR16 one below the signed range: 0xFFFF7FFF is -32769. */
	{ "addr16 below", ZC_R_PPC_ADDR16, 0xFFFF7FFFU, 0, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "fit" },

	/* ADDR16_LO of 0x12345678: the low half 0x5678. */
	{ "lo plain", ZC_R_PPC_ADDR16_LO, 0x12345678U, 0, 0, 0, 0, 1, 0, 0x5678, PPC_FIELD_HALF16, NULL },
	/* ADDR16_HI of 0x12345678: bits 16..31 are 0x1234. */
	{ "hi plain", ZC_R_PPC_ADDR16_HI, 0x12345678U, 0, 0, 0, 0, 1, 0, 0x1234, PPC_FIELD_HALF16, NULL },
	/* ADDR16_HA of 0x12345678: bit 15 is 0, so 0x1234. */
	{ "ha plain", ZC_R_PPC_ADDR16_HA, 0x12345678U, 0, 0, 0, 0, 1, 0, 0x1234, PPC_FIELD_HALF16, NULL },

	/* The #ha boundary, just below the carry: 0x12347FFF has low half 0x7FFF, so #lo is 0x7FFF, #hi and #ha 0x1234. */
	{ "lo below carry", ZC_R_PPC_ADDR16_LO, 0x12347FFFU, 0, 0, 0, 0, 1, 0, 0x7FFF, PPC_FIELD_HALF16, NULL },
	{ "hi below carry", ZC_R_PPC_ADDR16_HI, 0x12347FFFU, 0, 0, 0, 0, 1, 0, 0x1234, PPC_FIELD_HALF16, NULL },
	{ "ha below carry", ZC_R_PPC_ADDR16_HA, 0x12347FFFU, 0, 0, 0, 0, 1, 0, 0x1234, PPC_FIELD_HALF16, NULL },
	/* The #ha boundary, at the carry: 0x12348000 has low half 0x8000, so #lo is 0x8000, #hi 0x1234 and #ha 0x1235. */
	{ "lo at carry", ZC_R_PPC_ADDR16_LO, 0x12348000U, 0, 0, 0, 0, 1, 0, 0x8000, PPC_FIELD_HALF16, NULL },
	{ "hi at carry", ZC_R_PPC_ADDR16_HI, 0x12348000U, 0, 0, 0, 0, 1, 0, 0x1234, PPC_FIELD_HALF16, NULL },
	{ "ha at carry", ZC_R_PPC_ADDR16_HA, 0x12348000U, 0, 0, 0, 0, 1, 0, 0x1235, PPC_FIELD_HALF16, NULL },
	/* The #ha boundary built from the addend: 0 + 0x8000 gives #ha 1 and #lo 0x8000. */
	{ "ha from addend", ZC_R_PPC_ADDR16_HA, 0, 0, 0, 0, 0x8000, 1, 0, 1, PPC_FIELD_HALF16, NULL },
	{ "lo from addend", ZC_R_PPC_ADDR16_LO, 0, 0, 0, 0, 0x8000, 1, 0, 0x8000, PPC_FIELD_HALF16, NULL },
	/* The carry at the top: 0xFFFF8000 has #hi 0xFFFF, and #ha is (0xFFFF + 1) & 0xFFFF = 0. */
	{ "hi top", ZC_R_PPC_ADDR16_HI, 0xFFFF8000U, 0, 0, 0, 0, 1, 0, 0xFFFF, PPC_FIELD_HALF16, NULL },
	{ "ha wraps", ZC_R_PPC_ADDR16_HA, 0xFFFF8000U, 0, 0, 0, 0, 1, 0, 0, PPC_FIELD_HALF16, NULL },
	/* Just below it: 0xFFFF7FFF has #ha 0xFFFF. */
	{ "ha top", ZC_R_PPC_ADDR16_HA, 0xFFFF7FFFU, 0, 0, 0, 0, 1, 0, 0xFFFF, PPC_FIELD_HALF16, NULL },
	/* A negative addend: 0x20000 - 1 = 0x1FFFF, #lo 0xFFFF, #hi 1, #ha 2 (2 << 16 plus the signed -1 is 0x1FFFF). */
	{ "lo negative addend", ZC_R_PPC_ADDR16_LO, 0x20000, 0, 0, 0, -1, 1, 0, 0xFFFF, PPC_FIELD_HALF16, NULL },
	{ "hi negative addend", ZC_R_PPC_ADDR16_HI, 0x20000, 0, 0, 0, -1, 1, 0, 1, PPC_FIELD_HALF16, NULL },
	{ "ha negative addend", ZC_R_PPC_ADDR16_HA, 0x20000, 0, 0, 0, -1, 1, 0, 2, PPC_FIELD_HALF16, NULL },
	/* Bits past 32 do not count: 0x112340000 has the 32-bit value 0x12340000, so #ha is 0x1234. */
	{ "ha high bits dropped", ZC_R_PPC_ADDR16_HA, ((uint64_t)1 << 32) + 0x12340000U, 0, 0, 0, 0, 1, 0, 0x1234, PPC_FIELD_HALF16, NULL },

	/* REL24: S + A - P = 0x10001000 - 0x10000000 = 0x1000 bytes. */
	{ "rel24 forward", ZC_R_PPC_REL24, 0x10001000U, 0x10000000U, 0, 0, 0, 1, 0, 0x1000, PPC_FIELD_LOW24, NULL },
	/* REL24 backward: 0x10000000 - 0x10001000 = -0x1000. */
	{ "rel24 backward", ZC_R_PPC_REL24, 0x10000000U, 0x10001000U, 0, 0, 0, 1, 0, NEG(0x1000), PPC_FIELD_LOW24, NULL },
	/* REL24 with an addend: 0x2000 - 4 - 0x1000 = 0xFFC. */
	{ "rel24 addend", ZC_R_PPC_REL24, 0x2000, 0x1000, 0, 0, -4, 1, 0, 0xFFC, PPC_FIELD_LOW24, NULL },
	/* REL24 to the place itself. */
	{ "rel24 zero", ZC_R_PPC_REL24, 0x5000, 0x5000, 0, 0, 0, 1, 0, 0, PPC_FIELD_LOW24, NULL },
	/* REL24 at the top of the range: 0x1FFFFFC is 33554428 bytes forward. */
	{ "rel24 top", ZC_R_PPC_REL24, 0x10000000U + 0x1FFFFFC, 0x10000000U, 0, 0, 0, 1, 0, 0x1FFFFFC, PPC_FIELD_LOW24, NULL },
	/* REL24 at the bottom of the range: -0x2000000 is -33554432 bytes. */
	{ "rel24 bottom", ZC_R_PPC_REL24, 0x10000000U, 0x10000000U + 0x2000000, 0, 0, 0, 1, 0, NEG(0x2000000), PPC_FIELD_LOW24, NULL },
	/* REL24 one word above the range: 0x2000000 bytes. */
	{ "rel24 above", ZC_R_PPC_REL24, 0x10000000U + 0x2000000, 0x10000000U, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "range" },
	/* REL24 one word below the range: -0x2000004 bytes. */
	{ "rel24 below", ZC_R_PPC_REL24, 0x10000000U, 0x10000000U + 0x2000004, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "range" },
	/* REL24 of a distance that is no multiple of 4: 0x1002 - 0x1000. */
	{ "rel24 misaligned two", ZC_R_PPC_REL24, 0x1002, 0x1000, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "multiple of 4" },
	/* REL24 of an odd distance: 0x1001 - 0x1000. */
	{ "rel24 misaligned one", ZC_R_PPC_REL24, 0x1001, 0x1000, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "multiple of 4" },
	/* REL24 across the top of the 32-bit space: 0x10 - 0xFFFFFFF0 is 0x20 modulo 2^32, a short forward branch. */
	{ "rel24 wraps", ZC_R_PPC_REL24, 0x10, 0xFFFFFFF0U, 0, 0, 0, 1, 0, 0x20, PPC_FIELD_LOW24, NULL },

	/* PLTREL24 of a static link: S + A - P = 0x10002000 - 0x10000000 = 0x2000, like REL24. */
	{ "pltrel24 static", ZC_R_PPC_PLTREL24, 0x10002000U, 0x10000000U, 0, 0, 0, 1, 0, 0x2000, PPC_FIELD_LOW24, NULL },
	/* PLTREL24 of a static link, backward: 0x1000 - 0x1100 = -0x100. */
	{ "pltrel24 static backward", ZC_R_PPC_PLTREL24, 0x1000, 0x1100, 0, 0, 0, 1, 0, NEG(0x100), PPC_FIELD_LOW24, NULL },
	/* PLTREL24 of a static link past the range: 0x2000000. */
	{ "pltrel24 static above", ZC_R_PPC_PLTREL24, 0x10000000U + 0x2000000, 0x10000000U, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "range" },
	/* PLTREL24 of a static link with an addend: 0x2000 + 8 - 0x1000 = 0x1008. */
	{ "pltrel24 static addend", ZC_R_PPC_PLTREL24, 0x2000, 0x1000, 0, 0, 8, 1, 0, 0x1008, PPC_FIELD_LOW24, NULL },
	/* PLTREL24 of a static link at the top of the range: 0x1FFFFFC. */
	{ "pltrel24 static top", ZC_R_PPC_PLTREL24, 0x10000000U + 0x1FFFFFC, 0x10000000U, 0, 0, 0, 1, 0, 0x1FFFFFC, PPC_FIELD_LOW24, NULL },
	/* PLTREL24 of a static link at the bottom of the range: -0x2000000. */
	{ "pltrel24 static bottom", ZC_R_PPC_PLTREL24, 0x10000000U, 0x10000000U + 0x2000000, 0, 0, 0, 1, 0, NEG(0x2000000), PPC_FIELD_LOW24, NULL },
	/* PLTREL24 of a static link one word below the range: -0x2000004. */
	{ "pltrel24 static below", ZC_R_PPC_PLTREL24, 0x10000000U, 0x10000000U + 0x2000004, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "range" },
	/* PLTREL24 of a static link, misaligned: 2. */
	{ "pltrel24 static misaligned", ZC_R_PPC_PLTREL24, 0x1002, 0x1000, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "multiple of 4" },
	/* PLTREL24 of a link that is not static is made by the dynamic interface. */
	{ "pltrel24 dynamic", ZC_R_PPC_PLTREL24, 0x10002000U, 0x10000000U, 0, 0, 0, 0, -1, 0, PPC_FIELD_NONE, "PLT" },

	/* REL14: S + A - P = 0x2000 - 0x1000 = 0x1000 bytes. */
	{ "rel14 forward", ZC_R_PPC_REL14, 0x2000, 0x1000, 0, 0, 0, 1, 0, 0x1000, PPC_FIELD_LOW14, NULL },
	/* REL14 backward: 0x1000 - 0x2000 = -0x1000. */
	{ "rel14 backward", ZC_R_PPC_REL14, 0x1000, 0x2000, 0, 0, 0, 1, 0, NEG(0x1000), PPC_FIELD_LOW14, NULL },
	/* REL14 at the top of the range: 0x7FFC is 32764 bytes. */
	{ "rel14 top", ZC_R_PPC_REL14, 0x1000 + 0x7FFC, 0x1000, 0, 0, 0, 1, 0, 0x7FFC, PPC_FIELD_LOW14, NULL },
	/* REL14 at the bottom of the range: -0x8000 is -32768 bytes. */
	{ "rel14 bottom", ZC_R_PPC_REL14, 0x1000, 0x1000 + 0x8000, 0, 0, 0, 1, 0, NEG(0x8000), PPC_FIELD_LOW14, NULL },
	/* REL14 one word above the range: 0x8000 bytes. */
	{ "rel14 above", ZC_R_PPC_REL14, 0x1000 + 0x8000, 0x1000, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "range" },
	/* REL14 one word below the range: -0x8004 bytes. */
	{ "rel14 below", ZC_R_PPC_REL14, 0x1000, 0x1000 + 0x8004, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "range" },
	/* REL14 of a distance that is no multiple of 4: 0x7FFE. */
	{ "rel14 misaligned", ZC_R_PPC_REL14, 0x1000 + 0x7FFE, 0x1000, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "multiple of 4" },
	/* REL14 with an addend that makes it misaligned: 0x2000 + 1 - 0x1000. */
	{ "rel14 addend misaligned", ZC_R_PPC_REL14, 0x2000, 0x1000, 0, 0, 1, 1, -1, 0, PPC_FIELD_NONE, "multiple of 4" },

	/* REL32: S + A - P; 0x2000 - 4 - 0x1000 = 0xFFC. */
	{ "rel32 forward", ZC_R_PPC_REL32, 0x2000, 0x1000, 0, 0, -4, 1, 0, 0xFFC, PPC_FIELD_WORD32, NULL },
	/* REL32 backward: 0x1000 - 0x2000 = -0x1000, which is 0xFFFFF000 modulo 2^32. */
	{ "rel32 backward", ZC_R_PPC_REL32, 0x1000, 0x2000, 0, 0, 0, 1, 0, 0xFFFFF000U, PPC_FIELD_WORD32, NULL },
	/* REL32 across the top of the address space: 0x10 - 0xFFFFFFF0 - 4 is 0x1C modulo 2^32. */
	{ "rel32 wraps", ZC_R_PPC_REL32, 0x10, 0xFFFFFFF0U, 0, 0, -4, 1, 0, 0x1C, PPC_FIELD_WORD32, NULL },

	/* GOT16: G - GOT, the offset of the slot from the table's start: 0x10000010 - 0x10000000 = 0x10 (the addend plays no part). */
	{ "got16 slot", ZC_R_PPC_GOT16, 0, 0, 0x10000000U, 0x10000010U, 100, 1, 0, 0x10, PPC_FIELD_HALF16, NULL },
	/* GOT16 with the slot below the table start: 0x0FFFFFF0 - 0x10000000 = -0x10. */
	{ "got16 below", ZC_R_PPC_GOT16, 0, 0, 0x10000000U, 0x0FFFFFF0U, 0, 1, 0, NEG(0x10), PPC_FIELD_HALF16, NULL },
	/* GOT16 at the top of the signed range: 0x7FFF. */
	{ "got16 top", ZC_R_PPC_GOT16, 0, 0, 0x10000000U, 0x10007FFFU, 0, 1, 0, 0x7FFF, PPC_FIELD_HALF16, NULL },
	/* GOT16 one above it: 0x8000. */
	{ "got16 above", ZC_R_PPC_GOT16, 0, 0, 0x10000000U, 0x10008000U, 0, 1, -1, 0, PPC_FIELD_NONE, "fit" },
	/* GOT16 at the bottom of the signed range: -0x8000. */
	{ "got16 bottom", ZC_R_PPC_GOT16, 0, 0, 0x10008000U, 0x10000000U, 0, 1, 0, NEG(0x8000), PPC_FIELD_HALF16, NULL },
	/* GOT16 one below it: -0x8001. */
	{ "got16 below range", ZC_R_PPC_GOT16, 0, 0, 0x10008001U, 0x10000000U, 0, 1, -1, 0, PPC_FIELD_NONE, "fit" },
	/*
	 * GOT16_LO, _HI and _HA of the offset 0x22349234 - 0x10001234 = 0x12348000: #lo 0x8000, #hi 0x1234, #ha 0x1235.
	 * The table start has a low half of its own and the addend is 0x18000, neither of which may reach the answer.
	 */
	{ "got16 lo", ZC_R_PPC_GOT16_LO, 0, 0, 0x10001234U, 0x22349234U, 0x18000, 1, 0, 0x8000, PPC_FIELD_HALF16, NULL },
	{ "got16 hi", ZC_R_PPC_GOT16_HI, 0, 0, 0x10001234U, 0x22349234U, 0x18000, 1, 0, 0x1234, PPC_FIELD_HALF16, NULL },
	{ "got16 ha", ZC_R_PPC_GOT16_HA, 0, 0, 0x10001234U, 0x22349234U, 0x18000, 1, 0, 0x1235, PPC_FIELD_HALF16, NULL },
	/* GOT16_HA of the offset 0x22349233 - 0x10001234 = 0x12347FFF: no carry, 0x1234. */
	{ "got16 ha below carry", ZC_R_PPC_GOT16_HA, 0, 0, 0x10001234U, 0x22349233U, 0x18000, 1, 0, 0x1234, PPC_FIELD_HALF16, NULL },

	/* REL16: S + A - P = 0x10001000 - 0x10000000 = 0x1000. */
	{ "rel16 forward", ZC_R_PPC_REL16, 0x10001000U, 0x10000000U, 0, 0, 0, 1, 0, 0x1000, PPC_FIELD_HALF16, NULL },
	/* REL16 backward: 0x1000 - 0x1004 = -4. */
	{ "rel16 backward", ZC_R_PPC_REL16, 0x1000, 0x1004, 0, 0, 0, 1, 0, NEG(4), PPC_FIELD_HALF16, NULL },
	/* REL16 with an addend: 0x2000 + 4 - 0x1000 = 0x1004. */
	{ "rel16 addend", ZC_R_PPC_REL16, 0x2000, 0x1000, 0, 0, 4, 1, 0, 0x1004, PPC_FIELD_HALF16, NULL },
	/* REL16 at the top of the signed range: 0x7FFF. */
	{ "rel16 top", ZC_R_PPC_REL16, 0x1000 + 0x7FFF, 0x1000, 0, 0, 0, 1, 0, 0x7FFF, PPC_FIELD_HALF16, NULL },
	/* REL16 one above it: 0x8000. */
	{ "rel16 above", ZC_R_PPC_REL16, 0x1000 + 0x8000, 0x1000, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "fit" },
	/* REL16 at the bottom of the signed range: -0x8000. */
	{ "rel16 bottom", ZC_R_PPC_REL16, 0x1000, 0x1000 + 0x8000, 0, 0, 0, 1, 0, NEG(0x8000), PPC_FIELD_HALF16, NULL },
	/* REL16 one below it: -0x8001. */
	{ "rel16 below", ZC_R_PPC_REL16, 0x1000, 0x1000 + 0x8001, 0, 0, 0, 1, -1, 0, PPC_FIELD_NONE, "fit" },
	/* REL16_LO, _HI and _HA of 0x00012344 (the distance of the prologue that finds the GOT): #lo 0x2344, #hi 1, #ha 1. */
	{ "rel16 lo", ZC_R_PPC_REL16_LO, 0x10012344U, 0x10000000U, 0, 0, 0, 1, 0, 0x2344, PPC_FIELD_HALF16, NULL },
	{ "rel16 hi", ZC_R_PPC_REL16_HI, 0x10012344U, 0x10000000U, 0, 0, 0, 1, 0, 1, PPC_FIELD_HALF16, NULL },
	{ "rel16 ha", ZC_R_PPC_REL16_HA, 0x10012344U, 0x10000000U, 0, 0, 0, 1, 0, 1, PPC_FIELD_HALF16, NULL },
	/* The #ha boundary in a distance: 0x00017FFF has #lo 0x7FFF, #hi 1, #ha 1. */
	{ "rel16 lo below carry", ZC_R_PPC_REL16_LO, 0x10017FFFU, 0x10000000U, 0, 0, 0, 1, 0, 0x7FFF, PPC_FIELD_HALF16, NULL },
	{ "rel16 ha below carry", ZC_R_PPC_REL16_HA, 0x10017FFFU, 0x10000000U, 0, 0, 0, 1, 0, 1, PPC_FIELD_HALF16, NULL },
	/* The distance 0x00018000 has #lo 0x8000, #hi 1, #ha 2. */
	{ "rel16 lo at carry", ZC_R_PPC_REL16_LO, 0x10018000U, 0x10000000U, 0, 0, 0, 1, 0, 0x8000, PPC_FIELD_HALF16, NULL },
	{ "rel16 hi at carry", ZC_R_PPC_REL16_HI, 0x10018000U, 0x10000000U, 0, 0, 0, 1, 0, 1, PPC_FIELD_HALF16, NULL },
	{ "rel16 ha at carry", ZC_R_PPC_REL16_HA, 0x10018000U, 0x10000000U, 0, 0, 0, 1, 0, 2, PPC_FIELD_HALF16, NULL },
	/* The addend counts: 0x10000000 + 0x18000 - 0x10000000 is the distance 0x18000, #lo 0x8000, #hi 1, #ha 2. */
	{ "rel16 lo addend", ZC_R_PPC_REL16_LO, 0x10000000U, 0x10000000U, 0, 0, 0x18000, 1, 0, 0x8000, PPC_FIELD_HALF16, NULL },
	{ "rel16 hi addend", ZC_R_PPC_REL16_HI, 0x10000000U, 0x10000000U, 0, 0, 0x18000, 1, 0, 1, PPC_FIELD_HALF16, NULL },
	{ "rel16 ha addend", ZC_R_PPC_REL16_HA, 0x10000000U, 0x10000000U, 0, 0, 0x18000, 1, 0, 2, PPC_FIELD_HALF16, NULL },
	/* The distance 0xFFFF is the last one before #hi becomes 1: #lo 0xFFFF, #hi 0, #ha 1. */
	{ "rel16 lo under one", ZC_R_PPC_REL16_LO, 0x1000FFFFU, 0x10000000U, 0, 0, 0, 1, 0, 0xFFFF, PPC_FIELD_HALF16, NULL },
	{ "rel16 hi under one", ZC_R_PPC_REL16_HI, 0x1000FFFFU, 0x10000000U, 0, 0, 0, 1, 0, 0, PPC_FIELD_HALF16, NULL },
	{ "rel16 ha under one", ZC_R_PPC_REL16_HA, 0x1000FFFFU, 0x10000000U, 0, 0, 0, 1, 0, 1, PPC_FIELD_HALF16, NULL },
	/* A backward distance of -4 is 0xFFFFFFFC: #lo 0xFFFC, #hi 0xFFFF, #ha (0xFFFF + 1) & 0xFFFF = 0. */
	{ "rel16 lo backward", ZC_R_PPC_REL16_LO, 0x1000, 0x1004, 0, 0, 0, 1, 0, 0xFFFC, PPC_FIELD_HALF16, NULL },
	{ "rel16 hi backward", ZC_R_PPC_REL16_HI, 0x1000, 0x1004, 0, 0, 0, 1, 0, 0xFFFF, PPC_FIELD_HALF16, NULL },
	{ "rel16 ha backward", ZC_R_PPC_REL16_HA, 0x1000, 0x1004, 0, 0, 0, 1, 0, 0, PPC_FIELD_HALF16, NULL },
	/* A backward distance of -0x10000 - 4 is 0xFFFEFFFC: #hi 0xFFFE, #ha 0xFFFF. */
	{ "rel16 hi backward far", ZC_R_PPC_REL16_HI, 0x1000, 0x1000 + 0x10004, 0, 0, 0, 1, 0, 0xFFFE, PPC_FIELD_HALF16, NULL },
	{ "rel16 ha backward far", ZC_R_PPC_REL16_HA, 0x1000, 0x1000 + 0x10004, 0, 0, 0, 1, 0, 0xFFFF, PPC_FIELD_HALF16, NULL }
};

/*
 * The relocation types of the thread-local storage ABI (Table 4-36), whose values this arithmetic does not compute.
 */
static const uint32_t tls_types[] = {
	ZC_R_PPC_TLS, ZC_R_PPC_TPREL16, ZC_R_PPC_TPREL16_LO, ZC_R_PPC_TPREL16_HI, ZC_R_PPC_TPREL16_HA, ZC_R_PPC_TPREL32,
	ZC_R_PPC_DTPREL16, ZC_R_PPC_DTPREL16_LO, ZC_R_PPC_DTPREL16_HI, ZC_R_PPC_DTPREL16_HA, ZC_R_PPC_DTPREL32,
	ZC_R_PPC_GOT_TLSGD16, ZC_R_PPC_GOT_TLSGD16_LO, ZC_R_PPC_GOT_TLSGD16_HI, ZC_R_PPC_GOT_TLSGD16_HA,
	ZC_R_PPC_GOT_TLSLD16, ZC_R_PPC_GOT_TLSLD16_LO, ZC_R_PPC_GOT_TLSLD16_HI, ZC_R_PPC_GOT_TLSLD16_HA,
	ZC_R_PPC_GOT_TPREL16, ZC_R_PPC_GOT_TPREL16_LO, ZC_R_PPC_GOT_TPREL16_HI, ZC_R_PPC_GOT_TPREL16_HA,
	ZC_R_PPC_TLSGD, ZC_R_PPC_TLSLD
};

/*
 * The relocation types that a dynamic linker writes into a loaded image and a static link never sees.
 */
static const uint32_t dynamic_types[] = {
	ZC_R_PPC_COPY, ZC_R_PPC_GLOB_DAT, ZC_R_PPC_JMP_SLOT, ZC_R_PPC_RELATIVE, ZC_R_PPC_DTPMOD32
};

/*
 * The types of Table 4-9 that this arithmetic does not handle (the absolute branches, which also need the AA bit, the
 * branch-prediction forms, the small-data and section-offset forms, and the types of the 64-bit ABI), and numbers that
 * are no type at all.
 */
static const uint32_t unknown_types[] = {
	ZC_R_PPC_ADDR24, ZC_R_PPC_ADDR14, ZC_R_PPC_ADDR14_BRTAKEN, ZC_R_PPC_ADDR14_BRNTAKEN,
	ZC_R_PPC_REL14_BRTAKEN, ZC_R_PPC_REL14_BRNTAKEN, ZC_R_PPC_LOCAL24PC, ZC_R_PPC_UADDR32, ZC_R_PPC_UADDR16,
	ZC_R_PPC_PLT32, ZC_R_PPC_PLTREL32, ZC_R_PPC_PLT16_LO, ZC_R_PPC_PLT16_HI, ZC_R_PPC_PLT16_HA,
	ZC_R_PPC_SECTOFF, ZC_R_PPC_SECTOFF_LO, ZC_R_PPC_SECTOFF_HI, ZC_R_PPC_SECTOFF_HA, ZC_R_PPC_ADDR30,
	32, 38, 66, 97, 100, 101, 216, 248, 253, 255, 256, 0xFFFFFFFFU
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
	input->GOT = one->GOT;
	input->G = one->G;
	input->A = one->A;
	input->is_static = one->is_static;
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
		result = p32_reloc_compute(&input, &value, &field, &message);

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
	input.GOT = 0x3000;
	input.G = 0x3010;
	input.A = 4;
	input.is_static = 1;

	/* Computes it from outputs that are not the answer. */
	before = check_failures;
	value = 0xDEADBEEFU;
	field = PPC_FIELD_LOW14;
	message = NULL;
	result = p32_reloc_compute(&input, &value, &field, &message);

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

	/* Refuses it without a place for the message. */
	CHECK_I64(p32_reloc_compute(&input, &value, &field, NULL), -1);

	/* Refuses a thread-local type and a dynamic-only type without one. */
	input.type = ZC_R_PPC_TPREL16;
	CHECK_I64(p32_reloc_compute(&input, &value, &field, NULL), -1);
	input.type = ZC_R_PPC_GLOB_DAT;
	CHECK_I64(p32_reloc_compute(&input, &value, &field, NULL), -1);

	/* Refuses a 16-bit value out of range without a place for the message. */
	input.type = ZC_R_PPC_ADDR16;
	input.A = 0x8000;
	CHECK_I64(p32_reloc_compute(&input, &value, &field, NULL), -1);

	/* Refuses a misaligned and a far branch without one. */
	input.type = ZC_R_PPC_REL24;
	input.A = 2;
	CHECK_I64(p32_reloc_compute(&input, &value, &field, NULL), -1);
	input.A = 0x2000000;
	CHECK_I64(p32_reloc_compute(&input, &value, &field, NULL), -1);

	/* Refuses a PLT call of a dynamic link without one. */
	input.type = ZC_R_PPC_PLTREL24;
	input.A = 0;
	input.is_static = 0;
	CHECK_I64(p32_reloc_compute(&input, &value, &field, NULL), -1);

	/* Answers an ordinary value without a place for the message. */
	input.type = ZC_R_PPC_ADDR16_LO;
	input.A = 0x1234;
	CHECK_I64(p32_reloc_compute(&input, &value, &field, NULL), 0);
	CHECK_U64(value, 0x1234);
	CHECK_I64(field, PPC_FIELD_HALF16);
}

/*
 * Checks that the answers go into the field of an instruction the way ppc_field_put writes them.
 *
 * The words are worked out by hand.  bl is opcode 18 with LK set: 0x48000001.  The LI field is bits 6..29 of the
 * word, so a distance d (a multiple of 4) adds d & 0x03FFFFFC.  lis r3,0 is 0x3C600000 and addi r3,r3,0 is 0x38630000;
 * the half16 field is the low half of the word, which is the halfword at offset 2 that ppc_field_put is given.  bc 12,2,0 is 0x41820000 and its BD field is bits 16..29.
 */
static void
test_reloc_into_fields(void)
{
	struct ppc_reloc_input input;
	unsigned char place[4];
	unsigned char expected[4];
	uint64_t value;
	enum ppc_field field;
	const char *message;

	/* A bl forward by 0x1000 bytes: 0x48000001 + 0x1000 = 0x48001001. */
	memset(&input, 0, sizeof(input));
	input.type = ZC_R_PPC_REL24;
	input.S = 0x10001000U;
	input.P = 0x10000000U;
	set_bytes(place, 0x48, 0x00, 0x00, 0x01);
	CHECK_I64(p32_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0x48, 0x00, 0x10, 0x01);
	CHECK_MEM(place, expected, 4);

	/* A bl backward by 0x1000 bytes: the field is -0x1000 & 0x03FFFFFC = 0x03FFF000, so the word is 0x4BFFF001. */
	input.S = 0x10000000U;
	input.P = 0x10001000U;
	set_bytes(place, 0x48, 0x00, 0x00, 0x01);
	CHECK_I64(p32_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0x4B, 0xFF, 0xF0, 0x01);
	CHECK_MEM(place, expected, 4);

	/* A bc forward by 0x40 bytes: 0x41820000 + 0x40 = 0x41820040. */
	input.type = ZC_R_PPC_REL14;
	input.S = 0x10000040U;
	input.P = 0x10000000U;
	set_bytes(place, 0x41, 0x82, 0x00, 0x00);
	CHECK_I64(p32_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0x41, 0x82, 0x00, 0x40);
	CHECK_MEM(place, expected, 4);

	/* lis r3, sym@ha with sym = 0x12348000 gives 0x1235: the word is 0x3C601235. */
	input.type = ZC_R_PPC_ADDR16_HA;
	input.S = 0x12348000U;
	input.P = 0;
	set_bytes(place, 0x3C, 0x60, 0x00, 0x00);
	CHECK_I64(p32_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place + 2, field, value, &message), 0);
	set_bytes(expected, 0x3C, 0x60, 0x12, 0x35);
	CHECK_MEM(place, expected, 4);

	/* addi r3, r3, sym@l with the same symbol gives 0x8000: the word is 0x38638000. */
	input.type = ZC_R_PPC_ADDR16_LO;
	set_bytes(place, 0x38, 0x63, 0x00, 0x00);
	CHECK_I64(p32_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place + 2, field, value, &message), 0);
	set_bytes(expected, 0x38, 0x63, 0x80, 0x00);
	CHECK_MEM(place, expected, 4);

	/* addi r3, r3, -4 as a signed ADDR16 of 0xFFFFFFFC: the half is 0xFFFC, the word is 0x3863FFFC. */
	input.type = ZC_R_PPC_ADDR16;
	input.S = 0xFFFFFFFCU;
	set_bytes(place, 0x38, 0x63, 0x00, 0x00);
	CHECK_I64(p32_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place + 2, field, value, &message), 0);
	set_bytes(expected, 0x38, 0x63, 0xFF, 0xFC);
	CHECK_MEM(place, expected, 4);

	/* The word32 of ADDR32 0x10000010: the bytes 10 00 00 10 in big endian order. */
	input.type = ZC_R_PPC_ADDR32;
	input.S = 0x10000010U;
	memset(place, 0xAA, 4);
	CHECK_I64(p32_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0x10, 0x00, 0x00, 0x10);
	CHECK_MEM(place, expected, 4);

	/* The word32 of REL32 backward by 0x1000 is 0xFFFFF000: the bytes FF FF F0 00. */
	input.type = ZC_R_PPC_REL32;
	input.S = 0x1000;
	input.P = 0x2000;
	CHECK_I64(p32_reloc_compute(&input, &value, &field, &message), 0);
	CHECK_I64(ppc_field_put(place, field, value, &message), 0);
	set_bytes(expected, 0xFF, 0xFF, 0xF0, 0x00);
	CHECK_MEM(place, expected, 4);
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
	test_reloc_into_fields();

	/* Reports the counts. */
	status = check_report("test_p32_reloc");
	return status;
}
