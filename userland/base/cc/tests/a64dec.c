/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The independent arm64 decoder of the round-trip tests, written from the
 * architecture reference without reading the encoder.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "arm64/a64.h"
#include "tests/a64dec.h"

/*
 * Decodes one instruction word at address: 0, or -1 for an encoding outside the subset.
 */
int
a64dec_decode(
	uint32_t word,
	uint64_t address,
	struct a64dec_inst *out)
{
	ZC_UNUSED_PARAMETER(word);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return -1;
}
