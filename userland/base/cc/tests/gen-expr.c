/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The gen-expr tool: writes a random C90 program free of undefined
 * behaviour from a seed, for the differential tests.  Usage: gen-expr SEED
 * [SIZE].  The random numbers are xorshift64* from the seed, never the
 * host's rand.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#include "lib/zc.h"

/*
 * Writes one random program to the standard output.
 */
int
main(
	int argc,
	char **argv)
{
	ZC_UNUSED_PARAMETER(argc);
	ZC_UNUSED_PARAMETER(argv);

	ZC_STUB();
	return 2;
}
