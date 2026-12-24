/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arm64 helpers the compiler, the assembler and the linker share: the
 * logical and add/sub immediate encodings and the writing of a resolved
 * value into the field a relocation names.
 *
 * a64_patch_field takes the value a relocation computes before its field is
 * cut out: S + A - P for a branch, Page(S + A) - Page(P) for a page
 * relocation, S + A (or the offset in the thread block) for a low-12-bit
 * one.  The function itself takes the bits the field holds, scales a load or
 * store offset by the access size, and refuses a value out of range or
 * misaligned, so that the assembler and the linker place every field once.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "arm64/a64.h"

static uint64_t a64_rotate_right(uint64_t element, unsigned count, unsigned width);
static unsigned a64_count_ones(uint64_t value);
static int a64_check_signed(int64_t value, unsigned bits);
static int a64_patch_branch(uint32_t *word, int64_t value, unsigned bits, unsigned low_bit, const char **message);
static int a64_patch_address(uint32_t *word, int64_t value, int page, int checked, const char **message);
static int a64_patch_low12(uint32_t *word, int64_t value, unsigned scale_log2, int checked, const char **message);
static int a64_patch_wide(uint32_t *word, int64_t value, const char **message);
static int a64_patch_wide_signed(uint32_t *word, int64_t value, const char **message);
static int a64_patch_group(uint32_t *word, int64_t value, unsigned group, int checked, const char **message);

/*
 * Tells whether value is a logical (bitmask) immediate of width bits: 1 with its N, immr and imms fields, or 0.
 *
 * Procedure referenced: [ARMARM] DecodeBitMasks run backwards: the value is
 * a run of ones, rotated, repeated to fill the register, with the size of
 * the repeating element written in the high bits of imms.
 */
int
a64_logical_immediate(
	uint64_t value,
	unsigned width,
	unsigned *n,
	unsigned *immr,
	unsigned *imms)
{
	uint64_t all_ones;
	uint64_t mask;
	uint64_t element;
	uint64_t part;
	unsigned size;
	unsigned shift;
	unsigned count;
	unsigned rotation;
	uint64_t run;
	int repeats;

	/* Only a 32-bit or a 64-bit register has a bitmask immediate. */
	if (width != 32 && width != 64)
		return 0;

	/* Takes the bits that the width holds and refuses all zeros and all ones, which no field can describe. */
	all_ones = ~(uint64_t)0;
	if (width == 32)
		all_ones = 0xFFFFFFFFUL;
	value &= all_ones;
	if (value == 0)
		return 0;
	if (value == all_ones)
		return 0;

	/* Finds the smallest element size whose repetition makes the whole value. */
	size = 2;
	repeats = 0;
	while (size <= width) {
		mask = all_ones;
		if (size < 64)
			mask = ((uint64_t)1 << size) - 1;
		element = value & mask;

		/* Checks that every further element of that size is the same. */
		repeats = 1;
		for (shift = size;
		     shift < width;
		     shift += size) {
			part = (value >> shift) & mask;
			if (part != element) {
				repeats = 0;
				break;
			}
		}
		if (repeats)
			break;

		size *= 2;
	}

	/* Every value of the width repeats at the width itself, so an element was found. */
	if (!repeats)
		return 0;

	/* The element must be a single run of ones, rotated: count the ones and find the rotation. */
	count = a64_count_ones(element);
	if (count == 0 || count >= size)
		return 0;
	for (rotation = 0;
	     rotation < size;
	     rotation++) {
		/* The run of count ones, turned right by this rotation within the element, is the element when the rotation is the right one. */
		run = ((uint64_t)1 << count) - 1;
		part = a64_rotate_right(run, rotation, size);
		if (part == element)
			break;
	}
	if (rotation == size)
		return 0;

	/* Writes the fields: N is set only for the 64-bit element, and the high bits of imms say how big the element is. */
	*n = 0;
	*immr = rotation;
	if (size == 64) {
		*n = 1;
		*imms = count - 1;
	} else {
		*imms = (0x3FU & ~(2 * size - 1)) | (count - 1);
	}

	/* Succeeded: value is a bitmask immediate. */
	return 1;
}

/*
 * Tells whether value is an add/sub immediate: 1 when it is 0..4095 or a multiple of 4096 up to 0xfff000, with its imm12 and shift flag; 0 otherwise.
 *
 * Values referenced: [ARMARM] ADD (immediate): imm12 is 12 bits, and sh = 1
 * shifts it left by 12.
 */
int
a64_add_immediate(
	uint64_t value,
	unsigned *imm12,
	unsigned *shift12)
{
	/* A value of up to 12 bits is the immediate itself. */
	if (value <= 0xFFF) {
		*imm12 = (unsigned)value;
		*shift12 = 0;
		return 1;
	}

	/* A multiple of 4096 up to 24 bits is the immediate shifted left by 12. */
	if ((value & 0xFFF) == 0 && value <= 0xFFF000) {
		*imm12 = (unsigned)(value >> 12);
		*shift12 = 1;
		return 1;
	}

	/* Any other value has no add/sub immediate form. */
	return 0;
}

/*
 * Writes a resolved value into the field of word that reloc_type names: 0, or -1 with message set when the value does not fit or is misaligned.
 *
 * Values referenced: [AAELF64] static relocations (the Operation and the
 * overflow check of each type), with the field positions of the instruction
 * pages of [ARMARM]: B and BL imm26 at 25:0, B.cond and CBZ imm19 at 23:5,
 * TBZ imm14 at 18:5, ADR and ADRP immlo at 30:29 and immhi at 23:5, ADD
 * and LDR imm12 at 21:10.
 */
int
a64_patch_field(
	uint32_t reloc_type,
	uint32_t *word,
	int64_t value,
	const char **message)
{
	int status;

	/* Chooses the field and the check of the relocation type. */
	switch (reloc_type) {
	case ZC_R_AARCH64_JUMP26:
	case ZC_R_AARCH64_CALL26:
		status = a64_patch_branch(word, value, 26, 0, message);
		break;

	case ZC_R_AARCH64_CONDBR19:
		status = a64_patch_branch(word, value, 19, 5, message);
		break;

	case ZC_R_AARCH64_TSTBR14:
		status = a64_patch_branch(word, value, 14, 5, message);
		break;

	case ZC_R_AARCH64_LD_PREL_LO19:
		status = a64_patch_branch(word, value, 19, 5, message);
		break;

	case ZC_R_AARCH64_MOVW_UABS_G0:
		status = a64_patch_wide(word, value, message);
		break;

	case ZC_R_AARCH64_MOVW_UABS_G0_NC:
		status = a64_patch_group(word, value, 0, 0, message);
		break;

	case ZC_R_AARCH64_MOVW_UABS_G1:
		status = a64_patch_group(word, value, 1, 1, message);
		break;

	case ZC_R_AARCH64_MOVW_UABS_G1_NC:
		status = a64_patch_group(word, value, 1, 0, message);
		break;

	case ZC_R_AARCH64_MOVW_UABS_G2:
		status = a64_patch_group(word, value, 2, 1, message);
		break;

	case ZC_R_AARCH64_MOVW_UABS_G2_NC:
		status = a64_patch_group(word, value, 2, 0, message);
		break;

	case ZC_R_AARCH64_MOVW_UABS_G3:
		status = a64_patch_group(word, value, 3, 0, message);
		break;

	case ZC_R_AARCH64_MOVW_SABS_G0:
		status = a64_patch_wide_signed(word, value, message);
		break;

	case ZC_R_AARCH64_ADR_PREL_LO21:
		status = a64_patch_address(word, value, 0, 1, message);
		break;

	case ZC_R_AARCH64_ADR_PREL_PG_HI21:
	case ZC_R_AARCH64_ADR_GOT_PAGE:
	case ZC_R_AARCH64_TLSGD_ADR_PAGE21:
	case ZC_R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21:
	case ZC_R_AARCH64_TLSDESC_ADR_PAGE21:
		status = a64_patch_address(word, value, 1, 1, message);
		break;

	case ZC_R_AARCH64_ADR_PREL_PG_HI21_NC:
		status = a64_patch_address(word, value, 1, 0, message);
		break;

	case ZC_R_AARCH64_ADD_ABS_LO12_NC:
	case ZC_R_AARCH64_TLSGD_ADD_LO12_NC:
	case ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSDESC_ADD_LO12:
	case ZC_R_AARCH64_LDST8_ABS_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC:
		status = a64_patch_low12(word, value, 0, 0, message);
		break;

	case ZC_R_AARCH64_LDST16_ABS_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC:
		status = a64_patch_low12(word, value, 1, 0, message);
		break;

	case ZC_R_AARCH64_LDST32_ABS_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC:
		status = a64_patch_low12(word, value, 2, 0, message);
		break;

	case ZC_R_AARCH64_LDST64_ABS_LO12_NC:
	case ZC_R_AARCH64_LD64_GOT_LO12_NC:
	case ZC_R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC:
	case ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC:
	case ZC_R_AARCH64_TLSDESC_LD64_LO12:
		status = a64_patch_low12(word, value, 3, 0, message);
		break;

	case ZC_R_AARCH64_LDST128_ABS_LO12_NC:
		status = a64_patch_low12(word, value, 4, 0, message);
		break;

	case ZC_R_AARCH64_TLSLE_ADD_TPREL_LO12:
	case ZC_R_AARCH64_TLSLE_LDST8_TPREL_LO12:
		status = a64_patch_low12(word, value, 0, 1, message);
		break;

	case ZC_R_AARCH64_TLSLE_LDST16_TPREL_LO12:
		status = a64_patch_low12(word, value, 1, 1, message);
		break;

	case ZC_R_AARCH64_TLSLE_LDST32_TPREL_LO12:
		status = a64_patch_low12(word, value, 2, 1, message);
		break;

	case ZC_R_AARCH64_TLSLE_LDST64_TPREL_LO12:
		status = a64_patch_low12(word, value, 3, 1, message);
		break;

	case ZC_R_AARCH64_TLSLE_ADD_TPREL_HI12:
		/* The thread offset of an add with its shift flag set: the upper 12 of 24 bits. */
		if (value < 0 || value >= ((int64_t)1 << 24)) {
			*message = "thread-local offset out of range";
			return -1;
		}
		*word = (*word & ~((uint32_t)0xFFF << 10)) | ((uint32_t)(value >> 12) << 10);
		status = 0;
		break;

	default:
		/* Any other type is not a field of an instruction. */
		*message = "relocation type does not name an instruction field";
		return -1;
	}

	/* Reports whether the field was written. */
	if (status != 0)
		return -1;

	/* Succeeded: the field holds the value. */
	return 0;
}

/*
 * Turns an element right within its width.
 */
static uint64_t
a64_rotate_right(
	uint64_t element,
	unsigned count,
	unsigned width)
{
	uint64_t mask;

	/* A rotation by zero is the element itself. */
	if (count == 0)
		return element;

	/* The bits shifted out of the bottom come back at the top of the width. */
	mask = ~(uint64_t)0;
	if (width < 64)
		mask = ((uint64_t)1 << width) - 1;
	return ((element >> count) | (element << (width - count))) & mask;
}

/*
 * Counts the one bits of a 64-bit value.
 */
static unsigned
a64_count_ones(
	uint64_t value)
{
	unsigned count;

	/* Clears the lowest set bit until none is left. */
	count = 0;
	while (value != 0) {
		value &= value - 1;
		count++;
	}

	/* The number of bits cleared. */
	return count;
}

/*
 * Tells whether a value is within the range of a signed field of that many bits.
 */
static int
a64_check_signed(
	int64_t value,
	unsigned bits)
{
	int64_t limit;

	/* The field holds -2^(bits-1) up to 2^(bits-1) - 1. */
	limit = (int64_t)1 << (bits - 1);
	if (value < -limit)
		return 0;
	if (value >= limit)
		return 0;

	/* The value fits. */
	return 1;
}

/*
 * Writes a word-aligned branch offset of a field of that many bits at low_bit.
 */
static int
a64_patch_branch(
	uint32_t *word,
	int64_t value,
	unsigned bits,
	unsigned low_bit,
	const char **message)
{
	uint32_t mask;
	int fits;

	/* An instruction address is a multiple of four, and so is every branch offset. */
	if ((value & 3) != 0) {
		*message = "branch target is not a multiple of 4 bytes";
		return -1;
	}

	/* The offset counted in words must fit the field. */
	fits = a64_check_signed(value, bits + 2);
	if (!fits) {
		*message = "branch target out of range";
		return -1;
	}

	/* Replaces the field with the offset in words. */
	mask = (uint32_t)(((uint32_t)1 << bits) - 1);
	*word = (*word & ~(mask << low_bit)) | ((((uint32_t)(value / 4)) & mask) << low_bit);

	/* Succeeded: the branch field is written. */
	return 0;
}

/*
 * Writes the 21-bit immediate of ADR or ADRP, in bytes or in pages.
 */
static int
a64_patch_address(
	uint32_t *word,
	int64_t value,
	int page,
	int checked,
	const char **message)
{
	uint32_t immediate;
	int fits;

	/* A page difference is a whole number of pages, counted by the field. */
	if (page) {
		if ((value & 0xFFF) != 0) {
			*message = "page offset is not a multiple of 4096";
			return -1;
		}
		value = value / 4096;
	}

	/* Refuses an offset that does not fit the signed 21 bits. */
	fits = a64_check_signed(value, 21);
	if (checked && !fits) {
		*message = "address offset out of range";
		return -1;
	}

	/* Splits the 21 bits into immlo (the low 2) and immhi (the upper 19). */
	immediate = (uint32_t)((uint64_t)value & 0x1FFFFF);
	*word = (*word & ~((uint32_t)3 << 29) & ~((uint32_t)0x7FFFF << 5)) | ((immediate & 3) << 29) | ((immediate >> 2) << 5);

	/* Succeeded: the address field is written. */
	return 0;
}

/*
 * Writes the low 12 bits of an address as the 12-bit offset of an add, load or store scaled by its access size.
 */
static int
a64_patch_low12(
	uint32_t *word,
	int64_t value,
	unsigned scale_log2,
	int checked,
	const char **message)
{
	uint32_t offset;

	/* A checked relocation refuses a value that is not a 12-bit offset. */
	if (checked && (value < 0 || value > 0xFFF)) {
		*message = "offset out of range";
		return -1;
	}

	/* The low 12 bits of the address are the byte offset in the page. */
	offset = (uint32_t)((uint64_t)value & 0xFFF);

	/* A scaled offset must be a multiple of the access size. */
	if ((offset & ((1U << scale_log2) - 1)) != 0) {
		*message = "offset is not a multiple of the access size";
		return -1;
	}

	/* Writes the offset counted in units of the access size. */
	*word = (*word & ~((uint32_t)0xFFF << 10)) | ((offset >> scale_log2) << 10);

	/* Succeeded: the offset field is written. */
	return 0;
}

/*
 * Writes a value of 16 bits as the immediate of a movz or movk.
 */
static int
a64_patch_wide(
	uint32_t *word,
	int64_t value,
	const char **message)
{
	/* The field holds an unsigned 16-bit number. */
	if (value < 0 || value > 0xFFFF) {
		*message = "the immediate does not fit in 16 bits";
		return -1;
	}

	/* Replaces the field, bits 20:5, with the value. */
	*word = (*word & ~((uint32_t)0xFFFF << 5)) | ((uint32_t)value << 5);

	/* Succeeded: the immediate is written. */
	return 0;
}

/*
 * Writes bits 16 group + 15 : 16 group of a value into the 16-bit immediate, refusing a checked value with bits above the group.
 *
 * Values referenced: [AAELF64] R_AARCH64_MOVW_UABS_G0_NC to G3: the chunk each takes, and the check 0 <= X < 2^(16 group + 16) of the types without _NC.
 */
static int
a64_patch_group(
	uint32_t *word,
	int64_t value,
	unsigned group,
	int checked,
	const char **message)
{
	uint64_t chunk;

	/* A checked group must hold the highest bits that are set. */
	if (checked && (value < 0 || ((uint64_t)value >> (16 * (group + 1))) != 0)) {
		*message = "the address does not fit the group";
		return -1;
	}

	/* Replaces the field, bits 20:5, with the chunk; hw was written by the encoder. */
	chunk = ((uint64_t)value >> (16 * group)) & 0xFFFF;
	*word = (*word & ~((uint32_t)0xFFFF << 5)) | ((uint32_t)chunk << 5);

	/* Succeeded: the immediate is written. */
	return 0;
}

/*
 * Writes a signed value of 17 bits as a movz of the value, or as a movn of its complement when the value is negative.
 *
 * Values referenced: [AAELF64] R_AARCH64_MOVW_SABS_G0: the field takes
 * bits 15:0 of the value, or of its complement with the instruction changed
 * to MOVN when the value is negative, and the check is -2^16 <= X < 2^16;
 * [ARMARM] MOVN and MOVZ differ only in bit 30 (opc 00 and 10).
 */
static int
a64_patch_wide_signed(
	uint32_t *word,
	int64_t value,
	const char **message)
{
	/* The value or its complement must be one 16-bit chunk. */
	if (value < -65536 || value > 65535) {
		*message = "the immediate does not fit in a movz or a movn";
		return -1;
	}

	/* A negative value is the complement in a movn, any other value a movz. */
	if (value < 0) {
		*word &= ~((uint32_t)1 << 30);
		value = ~value;
	} else {
		*word |= (uint32_t)1 << 30;
	}

	/* Writes the chunk into the field. */
	return a64_patch_wide(word, value, message);
}
