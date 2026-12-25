/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the self-test of the just-in-time compilers' macro assembler, with the
 * hooks "browser --js" and script-core give a script: mode 5 runs the machine
 * code of every operation on this machine, compares it with the same in C, and
 * looks at what the code did not give back to its caller.
 * jitdetail() is then the number of the calls compared, which the test's own
 * tables give, so it is the same on every machine: a change of those tables
 * (userland/desktop/libbrowser/vm/jit/masm-check.c) changes it here too.
 * Writes a line when it passed, and throws when it did not or when the build
 * has no macro assembler.
 */

/* The calls that are compared. */
var MASM_CALLS = 607040;

/* 0, the group that failed (its case is in the detail), or -1 when the build cannot run the test. */
var failed = jitselftest(5);
if (failed !== 0)
	throw new Error("masm: jitselftest(5) gave " + failed + ", detail " + jitdetail());

/* All of them ran. */
if (jitdetail() !== MASM_CALLS)
	throw new Error("masm: jitdetail() gave " + jitdetail() + ", not " + MASM_CALLS);
print("masm ok");
