/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The independent x86_64 decoder of the round-trip tests, written from the
 * instruction set reference without reading the encoder.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "x86_64/x64.h"
#include "tests/x64dec.h"

/*
 * Decodes the instruction at bytes: 0, or -1 for an encoding outside the subset or one that runs past length.
 */
int
x64dec_decode(
	const unsigned char *bytes,
	size_t length,
	struct x64dec_inst *out)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
	return -1;
}
