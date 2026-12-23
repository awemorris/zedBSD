/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The baseline just-in-time compiler.
 *
 * It holds the dispatcher only: the interpreter's loop asks it at a frame
 * whose code unit has a state of the compilers whether machine code runs the
 * frame.  No unit has machine code yet, so on every machine, with a macro
 * assembler or without, the interpreter runs every frame.
 */

#include "vm/jit/jit.h"
#include "vm/internal.h"
#include "vm/interpreter-run.h"
#include "base/base.h"

/*
 * Runs the frame's machine code from run->pc when its code unit has some
 * that may run.
 *
 * Returns 1 with what the code reported in *status (INTERPRETER_STEP with
 * run->pc at the instruction for the step, or a status of a call it made), or
 * 0 when the interpreter is to run the frame.  It makes no cell and reads no
 * clock.
 */
PORTABLE_NO_SANITIZE_FUNCTION
int
vm_jit_run(
	struct interpreter *run,
	int *status)
{
	UNUSED_PARAMETER(run);
	UNUSED_PARAMETER(status);

	/* No machine code: the interpreter runs the frame. */
	return 0;
}
