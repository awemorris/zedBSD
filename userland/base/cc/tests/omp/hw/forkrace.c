/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * fork() racing the OpenMP runtime's thread creation and fork handlers.
 * It runs only on real machines (zedBSD with dynamic and -static links, and
 * the host's gcc build), not under omprun or the interpreter, and uses the
 * C library's process, thread and dynamic-loading calls.
 *
 * usage: forkrace race|thread|dlopen
 *
 * Every wait has a watchdog: a child or grandchild that does not end in
 * time is killed and the mode fails.  The last line is "forkrace MODE:
 * PASS" or "forkrace MODE: FAIL <why>", and the exit status is 0 or 1.
 *
 * Mode "race" (built with -fopenmp): the parent forks 1000 children, one
 * after another, and waits for each with waitpid.  Each child starts with
 * an empty thread pool; its thread A opens the first parallel region with
 * num_threads(4) while its thread B, which never uses OpenMP, calls fork()
 * repeatedly at the same time.  Each grandchild opens a parallel region
 * with num_threads(2), checks that the body ran twice and ends with
 * _exit(0) (1 if not).  Thread B waits for each grandchild and checks
 * WIFEXITED with status 0, so an error inside the child-side fork handler
 * is seen; the child ends with 1 when it is not.  The parent fails on a child that does
 * not end in time or ends with a nonzero status.
 *
 * Mode "thread" (built with -fopenmp): thread X opens a parallel region
 * with num_threads(2) once, so the fork handlers are in place; then thread
 * Y, which never uses OpenMP, calls fork() 100 times.  The children are of
 * two kinds: (i) they end at once with _exit(0); (ii) they open a parallel
 * region with num_threads(2), check that the body ran twice and end with
 * _exit(0) (1 if not).  The parent waits for each child and checks
 * WIFEXITED with status 0.  A child-side handler that reads thread-local
 * data of the runtime would find nothing for Y and crash the child.
 *
 * Mode "dlopen" (built without -fopenmp and without -lzomp, dynamic link
 * only): thread Y is created first; then dlopen("libzomp.so", RTLD_NOW),
 * and thread X calls omp_get_max_threads through dlsym (the library's
 * constructor registers the fork handlers).  Y then calls fork() 100 times
 * with children of kind (i).  After dlclose of the handle Y forks 100 more
 * times with children of kind (i), and Y ends last.  The library stays
 * loaded after dlclose, so the handlers and the key destructor do not run
 * unmapped code.  Y's thread-local vector is the size it had before
 * dlopen, so a child that reads the library's thread-local data would block
 * growing it under the loader's lock; the watchdog then fails the mode.
 */

#include "omptest.h"

/*
 * Runs the mode named by the argument; the body is not written yet.
 */
int
main(void)
{
	return OMPTEST_TODO;
}
