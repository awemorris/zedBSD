/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ccrun tool: preprocesses and translates one C file, verifies the IR,
 * optionally optimizes it, and prints it (--emit-ir), checks only the
 * syntax (-fsyntax-only) or runs main in the interpreter.
 */

#include <stdio.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

/*
 * Translates and runs one C file in the interpreter.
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
