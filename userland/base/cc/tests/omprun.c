/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The omprun tool: runs an OpenMP test program with real threads on an
 * x86_64 host.
 *
 * Usage: omprun [-I DIR]... [-D NAME[=VALUE]]... FILE.c
 *
 * The program is preprocessed and translated with -fopenmp and -nostdinc by
 * the compiler's library into an x86_64 object (the module made with
 * may_be_shared 0, so a threadprivate variable is reached with local-exec
 * TPOFF32 references), the outlining pass runs, and x64run loads the object.
 * Its imports are bound to the OpenMP runtime built for the host (the
 * __zomp_* entries and the omp_* routines), to printf, malloc and free of
 * the host's C library, and abort to a shim of omprun; any other import is
 * an error.  The team size comes from OMP_NUM_THREADS as the runtime reads
 * it.  The abort shim (from any thread) flushes the standard output,
 * writes the line "omprun: abort" and ends the process with _exit(1), so
 * the process is not killed by SIGABRT and the last line is still
 * omprun's.
 *
 * Threadprivate variables live in a static thread-local area of the host
 * (tests/omprun_tls.c): x64run_load_tls binds each TPOFF32 reference to the
 * area's offset from the thread pointer plus the variable's offset, and the
 * __zomp_fork import is a shim that copies the .tdata image and clears the
 * .tbss part on each thread before it first calls the body.
 *
 * main is called with no arguments.  What the program wrote comes first;
 * the last line is "omprun: exit N" (written after main returns and the
 * output is flushed), "omprun: abort" (by the shim) or "omprun: compile
 * error".  The exit status is the program's exit value (so OMPTEST_TODO
 * passes through), 1 for an abort or a translation or load error, and 2 for
 * a usage error.
 */

#include <stdio.h>
#include <string.h>

#include "lib/zc.h"
#include "tests/x64run.h"
#include "../zomp/zomp.h"

/*
 * Translates, loads and runs the program named by the arguments.
 */
int
main(int argc, char **argv)
{
	ZC_UNUSED_PARAMETER(argc);
	ZC_UNUSED_PARAMETER(argv);
	ZC_STUB();
	return 2;
}
