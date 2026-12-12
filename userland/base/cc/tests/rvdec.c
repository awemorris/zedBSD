/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The independent riscv64 decoder of the round-trip tests, written from
 * the ISA manual without reading the encoder.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "riscv64/rv.h"
#include "tests/rvdec.h"

/*
 * Decodes one instruction word: 0, or -1 for an encoding outside the subset (compressed instructions included).
 */
int
rvdec_decode(
	uint32_t word,
	struct rvdec_inst *out)
{
	ZC_UNUSED_PARAMETER(word);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return -1;
}
