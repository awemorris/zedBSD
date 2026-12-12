/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The irrun tool: reads an IR text file, verifies it and runs it in the
 * interpreter.  Usage: irrun FILE.ir [ARG...].  The last line of output is
 * "irrun: exit N", "irrun: abort", "irrun: trap MESSAGE" or
 * "irrun: limit MESSAGE"; the exit status is 0 for EXIT, 1 otherwise.
 */

#include <stdio.h>

#include "lib/zc.h"
#include "ir/ir.h"

/*
 * Runs one IR file in the interpreter.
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
