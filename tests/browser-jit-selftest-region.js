/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the self-tests of the just-in-time compilers' code memory that need
 * no compiler, with the hooks "browser --js" and script-core give a script:
 * mode 0 puts, seals, runs and flushes code, and mode 4 commits and flushes
 * the memory many times over.  A mode passes when it gives 0 and counted
 * something (jitdetail), so that a build that cannot test does not pass.
 * Writes a line for each, and throws at the first that did not pass.
 */

/* Runs a mode of the self-test and writes that it passed. */
function check(name, mode) {
	var failed;

	/* 0, the stage that failed, or -1 when the build cannot run the test. */
	failed = jitselftest(mode);
	if (failed !== 0)
		throw new Error(name + ": jitselftest(" + mode + ") gave " + failed);

	/* The flushes that kept the addresses, or the rounds. */
	if (!(jitdetail() > 0))
		throw new Error(name + ": jitdetail() gave " + jitdetail());
	print(name + " ok");
}

check("region", 0);
check("commit", 4);
