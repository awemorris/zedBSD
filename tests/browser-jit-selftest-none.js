/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that the program has no macro assembler, and so no just-in-time
 * compiler: the assembler's self-test (jitselftest's mode 5) gives -1, and
 * the compilers' mode in effect is 0 though BROWSER_JIT=1 in the environment
 * asks for them.  It is for a build that is to have none; it throws in one
 * that has them.
 */

/* Writes a value, or throws when it is not the expected one. */
function check(name, value, expected) {
	/* The value is a number of the hooks. */
	if (value !== expected)
		throw new Error(name + ": " + value + ", not " + expected);
	print(name + " " + value);
}

check("masm", jitselftest(5), -1);
check("mode", jitmode(), 0);
