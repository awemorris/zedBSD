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
 */

#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "arm64/a64.h"

/*
 * Tells whether value is a logical (bitmask) immediate of width bits: 1 with its N, immr and imms fields, or 0.
 */
int
a64_logical_immediate(
	uint64_t value,
	unsigned width,
	unsigned *n,
	unsigned *immr,
	unsigned *imms)
{
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(width);
	ZC_UNUSED_PARAMETER(n);
	ZC_UNUSED_PARAMETER(immr);
	ZC_UNUSED_PARAMETER(imms);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether value is an add/sub immediate: 1 when it is 0..4095 or a multiple of 4096 up to 0xfff000, with its imm12 and shift flag; 0 otherwise.
 */
int
a64_add_immediate(
	uint64_t value,
	unsigned *imm12,
	unsigned *shift12)
{
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(imm12);
	ZC_UNUSED_PARAMETER(shift12);

	ZC_STUB();
	return 0;
}

/*
 * Writes a resolved value into the field of word that reloc_type names: 0, or -1 with message set when the value does not fit or is misaligned.
 */
int
a64_patch_field(
	uint32_t reloc_type,
	uint32_t *word,
	int64_t value,
	const char **message)
{
	ZC_UNUSED_PARAMETER(reloc_type);
	ZC_UNUSED_PARAMETER(word);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(message);

	ZC_STUB();
	return -1;
}
