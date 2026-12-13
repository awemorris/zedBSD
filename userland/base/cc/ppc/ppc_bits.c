/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PowerPC helpers the assembler and the linker share: the big endian
 * words, the insertion of a resolved value into the field a relocation or a
 * fixup names, and the 16-bit halves of an address.  They depend on nothing
 * of the assembler's core, so the linker, which does not contain the
 * assembler, links them.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

static void ppc_put_be64(unsigned char *place, uint64_t value);
static int64_t ppc_shift_right_signed(uint64_t value, unsigned count);

/*
 * Writes a 16-bit value, most significant byte first.
 */
void
ppc_put_be16(
	unsigned char *place,
	uint32_t value)
{
	/* The high byte comes first. */
	place[0] = (unsigned char)((value >> 8) & 0xFFU);
	place[1] = (unsigned char)(value & 0xFFU);
}

/*
 * Writes a 32-bit value, most significant byte first.
 */
void
ppc_put_be32(
	unsigned char *place,
	uint32_t value)
{
	/* The high byte comes first. */
	place[0] = (unsigned char)((value >> 24) & 0xFFU);
	place[1] = (unsigned char)((value >> 16) & 0xFFU);
	place[2] = (unsigned char)((value >> 8) & 0xFFU);
	place[3] = (unsigned char)(value & 0xFFU);
}

/*
 * Reads a 16-bit value, most significant byte first.
 */
uint32_t
ppc_get_be16(
	const unsigned char *place)
{
	/* The high byte comes first. */
	return ((uint32_t)place[0] << 8) | (uint32_t)place[1];
}

/*
 * Reads a 32-bit value, most significant byte first.
 */
uint32_t
ppc_get_be32(
	const unsigned char *place)
{
	/* The high byte comes first. */
	return ((uint32_t)place[0] << 24) |
	       ((uint32_t)place[1] << 16) |
	       ((uint32_t)place[2] << 8) |
	       (uint32_t)place[3];
}

/*
 * Writes value into the field of the given shape at place, big endian.
 *
 * Values are read as signed numbers.  A halfword takes -32768..65535 (the
 * adjusted halves of an address are signed or unsigned alike), a DS field
 * keeps the two low bits of the halfword, and the branch fields take a
 * multiple of 4 within their reach: 24-bit LI fields reach -2^25..2^25-4
 * bytes, 14-bit BD fields -2^15..2^15-4.  Returns 0, or -1 with message set.
 */
int
ppc_field_put(
	unsigned char *place,
	enum ppc_field field,
	uint64_t value,
	const char **message)
{
	int64_t number;
	uint32_t word;
	uint32_t half;

	/* Reads the value as a signed number, which is how every range below is stated. */
	number = (int64_t)value;

	/* Writes the field of the requested shape. */
	switch (field) {
	case PPC_FIELD_WORD32:
		if (number < -2147483647 - 1 || number > 4294967295) {
			*message = "value out of range for a 32-bit field";
			return -1;
		}
		ppc_put_be32(place, (uint32_t)(value & 0xFFFFFFFFU));
		return 0;

	case PPC_FIELD_DWORD64:
		ppc_put_be64(place, value);
		return 0;

	case PPC_FIELD_HALF16:
		if (number < -32768 || number > 65535) {
			*message = "value out of range for a 16-bit field";
			return -1;
		}
		ppc_put_be16(place, (uint32_t)(value & 0xFFFFU));
		return 0;

	case PPC_FIELD_HALF16DS:
		if (number < -32768 || number > 65535) {
			*message = "value out of range for a 16-bit field";
			return -1;
		}
		if ((value & 3U) != 0) {
			*message = "value is not a multiple of 4";
			return -1;
		}

		/* The two low bits of the halfword belong to the opcode. */
		half = ppc_get_be16(place);
		half = (half & 3U) | (uint32_t)(value & 0xFFFCU);
		ppc_put_be16(place, half);
		return 0;

	case PPC_FIELD_LOW24:
		if ((value & 3U) != 0) {
			*message = "branch distance is not a multiple of 4";
			return -1;
		}
		if (number < -33554432 || number > 33554428) {
			*message = "branch distance out of range";
			return -1;
		}

		/* The opcode and the AA and LK bits around the field stay. */
		word = ppc_get_be32(place);
		word = (word & ~0x03FFFFFCU) | (uint32_t)(value & 0x03FFFFFCU);
		ppc_put_be32(place, word);
		return 0;

	case PPC_FIELD_LOW14:
		if ((value & 3U) != 0) {
			*message = "branch distance is not a multiple of 4";
			return -1;
		}
		if (number < -32768 || number > 32764) {
			*message = "branch distance out of range";
			return -1;
		}

		/* The opcode, BO, BI, AA and LK around the field stay. */
		word = ppc_get_be32(place);
		word = (word & ~0x0000FFFCU) | (uint32_t)(value & 0x0000FFFCU);
		ppc_put_be32(place, word);
		return 0;

	default:
		break;
	}

	/* A field of no shape cannot be written. */
	*message = "no field to write";
	return -1;
}

/*
 * Returns the low 16 bits of an address (#lo).
 */
int64_t
ppc_lo(
	uint64_t x)
{
	/* Bits 0..15, never negative. */
	return (int64_t)(x & 0xFFFFU);
}

/*
 * Returns the address shifted right by 16, keeping the sign (#hi).
 */
int64_t
ppc_hi(
	uint64_t x)
{
	/* The upper bits are kept: the field's range check decides what fits. */
	return ppc_shift_right_signed(x, 16);
}

/*
 * Returns the address plus 0x8000 shifted right by 16, keeping the sign (#ha).
 *
 * The 0x8000 makes up for the low half being added as a signed number.
 */
int64_t
ppc_ha(
	uint64_t x)
{
	/* The sum wraps in 64 bits like the address does. */
	return ppc_shift_right_signed(x + 0x8000U, 16);
}

/*
 * Returns bits 32..47 of an address (#higher).
 */
uint64_t
ppc_higher(
	uint64_t x)
{
	return (x >> 32) & 0xFFFFU;
}

/*
 * Returns bits 32..47 of the address plus 0x8000 (#highera).
 */
uint64_t
ppc_highera(
	uint64_t x)
{
	return ((x + 0x8000U) >> 32) & 0xFFFFU;
}

/*
 * Returns bits 48..63 of an address (#highest).
 */
uint64_t
ppc_highest(
	uint64_t x)
{
	return x >> 48;
}

/*
 * Returns bits 48..63 of the address plus 0x8000 (#highesta).
 */
uint64_t
ppc_highesta(
	uint64_t x)
{
	return (x + 0x8000U) >> 48;
}

/*
 * Shifts a 64-bit value right, filling with its sign bit.
 */
static int64_t
ppc_shift_right_signed(
	uint64_t value,
	unsigned count)
{
	uint64_t shifted;
	uint64_t fill;

	/* A logical shift, then the bits above the shifted value take the sign. */
	shifted = value >> count;
	if ((value >> 63) != 0) {
		fill = ~(~(uint64_t)0 >> count);
		shifted |= fill;
	}

	/* A number with the top bit set is the negative number whose complement is the rest. */
	if (shifted > (uint64_t)INT64_MAX)
		return -(int64_t)(~shifted) - 1;
	return (int64_t)shifted;
}

/*
 * Writes a 64-bit value, most significant byte first.
 */
static void
ppc_put_be64(
	unsigned char *place,
	uint64_t value)
{
	/* The high word comes first. */
	ppc_put_be32(place, (uint32_t)(value >> 32));
	ppc_put_be32(place + 4, (uint32_t)(value & 0xFFFFFFFFU));
}
